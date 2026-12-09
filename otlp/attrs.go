package otlp

import (
	"sync"

	"go.opentelemetry.io/otel/attribute"
	otelmetric "go.opentelemetry.io/otel/metric"

	"github.com/segmentio/stats/v5"
)

// inlineTags is how many tags are canonicalized on the stack before a lookup
// has to allocate. A measure with more tags than this is rare; correctness is
// the same either way, only the cost of a cache hit changes.
const inlineTags = 16

// attributeCache maps a stable label combination to the measurement options
// built from it.
//
// Recording with WithAttributes rebuilt an attribute.Set and its KeyValues on
// every report: for three tags that is several allocations and hundreds of
// bytes, versus essentially none for a pre-built WithAttributeSet option, for
// every field of every measure. Reusing the options for a label combination the
// program has already reported removes those builds from the steady-state path,
// and makes a hit allocation-free.
//
// The options are stored already wrapped in their one-element slices. Go
// passes a slice to a variadic parameter as-is when it is expanded with "...",
// but allocates a fresh slice for a single unexpanded argument, so keeping the
// slices lets Add/Record be called without allocating.
//
// The cache is unbounded on purpose. Its keys are tag slices, i.e. label
// cardinality, and an OTLP handler already keeps one instrument (and its SDK
// aggregation state) per metric name and attribute set; a program with
// unbounded label cardinality exhausts memory in the SDK's aggregation map
// first. Bounding it here would only mean evicting entries that must then be
// rebuilt, trading the allocation cost back for a bookkeeping cost.
type attributeCache struct {
	mu      sync.RWMutex
	entries map[uint64][]*attributeEntry
}

// attributeEntry holds one label combination and the options built from it.
// tags is owned by the cache: it is a sorted, de-duplicated copy of a caller's
// tags, kept for comparing against later lookups. add and record hold the same
// attribute option wrapped in one-element slices, because Add and Record have
// distinct variadic option types.
type attributeEntry struct {
	tags   []stats.Tag
	add    []otelmetric.AddOption
	record []otelmetric.RecordOption
}

// lookup returns the cache entry for the given tags, which need not be sorted
// or unique. They are canonicalized the same way attribute.NewSet normalizes
// its input — sorted by name with the last value winning for a repeated name —
// so the same label set shares one entry whatever order the reports arrive in.
func (c *attributeCache) lookup(tags []stats.Tag) *attributeEntry {
	var buf [inlineTags]stats.Tag
	canonical := buf[:0]
	if len(tags) <= inlineTags {
		canonical = buf[:len(tags)]
	} else {
		canonical = make([]stats.Tag, len(tags))
	}
	copy(canonical, tags)
	canonical = stats.SortTags(canonical)

	h := hashTags(canonical)

	c.mu.RLock()
	for _, entry := range c.entries[h] {
		if tagsEqual(entry.tags, canonical) {
			c.mu.RUnlock()
			return entry
		}
	}
	c.mu.RUnlock()

	attrs := make([]attribute.KeyValue, len(canonical))
	for i, tag := range canonical {
		attrs[i] = attribute.String(tag.Name, tag.Value)
	}
	// attribute.NewSet sorts a copy of attrs and keeps the last value for a
	// repeated key; it is immutable afterwards and safe to share.
	opt := otelmetric.WithAttributeSet(attribute.NewSet(attrs...))

	// The entry owns copies: canonical may point into this goroutine's stack.
	owned := make([]stats.Tag, len(canonical))
	copy(owned, canonical)
	entry := &attributeEntry{
		tags:   owned,
		add:    []otelmetric.AddOption{opt},
		record: []otelmetric.RecordOption{opt},
	}

	c.mu.Lock()
	if c.entries == nil {
		c.entries = make(map[uint64][]*attributeEntry)
	}
	if existing := findEntry(c.entries[h], canonical); existing != nil {
		// Another goroutine built the same entry while this one did.
		entry = existing
	} else {
		c.entries[h] = append(c.entries[h], entry)
	}
	c.mu.Unlock()

	return entry
}

func findEntry(entries []*attributeEntry, tags []stats.Tag) *attributeEntry {
	for _, entry := range entries {
		if tagsEqual(entry.tags, tags) {
			return entry
		}
	}
	return nil
}

func tagsEqual(a, b []stats.Tag) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// hashTags is an FNV-1a hash over a canonical tag list. It is only a map
// bucket selector: entries in a bucket are still compared tag by tag, so a
// collision costs a comparison, never correctness.
func hashTags(tags []stats.Tag) uint64 {
	const (
		offset64 = 14695981039346656037
		prime64  = 1099511628211
	)

	h := uint64(offset64)
	for _, tag := range tags {
		for i := 0; i < len(tag.Name); i++ {
			h ^= uint64(tag.Name[i])
			h *= prime64
		}
		h ^= 0
		h *= prime64
		for i := 0; i < len(tag.Value); i++ {
			h ^= uint64(tag.Value[i])
			h *= prime64
		}
		h ^= 1
		h *= prime64
	}
	return h
}
