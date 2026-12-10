package otlp

import (
	"cmp"
	"slices"
	"sync"

	"go.opentelemetry.io/otel/attribute"
	otelmetric "go.opentelemetry.io/otel/metric"

	"github.com/segmentio/stats/v5"
)

// attributeCache turns the tag set of each measure into reusable OTel
// measurement options.
//
// Two correctness requirements drive the design:
//
//   - The series key is the tag set, not its order. Components that bypass
//     the engine and call HandleMeasures directly hand over tags in arbitrary
//     order, so tags are sorted and de-duplicated (last value wins, matching
//     stats.SortTags and attribute.NewSet) before anything is keyed on them.
//   - The same normalized set must always resolve to the same cached options.
//
// The hot path is allocation-free once a tag combination is known: the hasher
// and the scratch KeyValue slice live in a pooled workspace, the fingerprint
// is computed with attribute.Hasher — the same normalization-aware hash
// attribute.Set.Equivalent uses — and the map lookup then costs nothing but
// the lookup itself. New combinations pay for attribute.NewSet once, when
// they are first seen.
type attributeCache struct {
	mu      sync.RWMutex
	entries map[attribute.Distinct]*cachedAttributes
}

type cachedAttributes struct {
	set attribute.Set
	// Pre-spread option slices. Passing a single option to Add/Record makes
	// the variadic call allocate a fresh slice on every report; spreading one
	// of these prebuilt slices is allocation-free. The slices are allocated
	// once, when the attribute combination is first seen.
	add []otelmetric.AddOption
	rec []otelmetric.RecordOption
}

// attrWorkspace is the per-call scratch space. It is never shared between
// goroutines: a caller borrows one from the pool, uses it, and returns it
// before HandleMeasures returns.
type attrWorkspace struct {
	hasher *attribute.Hasher
	kvs    []attribute.KeyValue
}

var attrWorkspacePool = sync.Pool{
	New: func() any {
		return &attrWorkspace{
			hasher: attribute.NewHasher(),
			kvs:    make([]attribute.KeyValue, 0, 8),
		}
	},
}

func newAttributeCache() *attributeCache {
	return &attributeCache{entries: make(map[attribute.Distinct]*cachedAttributes)}
}

// Options for measures that carry no tags. The slices spread into the
// variadic instrument calls without allocating.
var (
	emptyAddOptions = []otelmetric.AddOption{otelmetric.WithAttributeSet(*attribute.EmptySet())}
	emptyRecOptions = []otelmetric.RecordOption{otelmetric.WithAttributeSet(*attribute.EmptySet())}
)

// get returns the cached options for the measure's tags, normalized into a
// canonical attribute set. It is safe for concurrent use. The returned
// pointer's slices are immutable and may be spread directly into instrument
// calls. A nil result means the measure had no usable tags; callers then use
// the empty*Options slices.
func (c *attributeCache) get(tags []stats.Tag) *cachedAttributes {
	w := attrWorkspacePool.Get().(*attrWorkspace)
	defer attrWorkspacePool.Put(w)

	w.kvs = w.kvs[:0]
	for _, tag := range tags {
		if tag.Name == "" {
			// Unnamed tags are discarded by stats.SortTags too.
			continue
		}
		w.kvs = append(w.kvs, attribute.String(tag.Name, tag.Value))
	}
	if len(w.kvs) == 0 {
		return nil
	}

	// Normalize to the canonical order: sorted by key, one value per key,
	// last value wins. attribute.Hasher.Write requires exactly this ordering
	// to produce the same Distinct as attribute.Set.Equivalent.
	slices.SortStableFunc(w.kvs, func(a, b attribute.KeyValue) int {
		return cmp.Compare(a.Key, b.Key)
	})
	w.kvs = dedupeKeyValues(w.kvs)

	w.hasher.Reset()
	for _, kv := range w.kvs {
		w.hasher.Write(kv)
	}
	distinct := w.hasher.Distinct()

	c.mu.RLock()
	entry, ok := c.entries[distinct]
	c.mu.RUnlock()
	if ok {
		return entry
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	// Re-check after acquiring the write lock: another goroutine may have
	// inserted the same set while we waited.
	if entry, ok = c.entries[distinct]; ok {
		return entry
	}

	// NewSet re-applies the same sort/dedupe normalization; feeding it the
	// already-normalized slice makes that a no-op. Its Equivalent equals the
	// fingerprint computed above because both run on the same ordered input.
	set := attribute.NewSet(w.kvs...)
	measurementOpt := otelmetric.WithAttributeSet(set)
	entry = &cachedAttributes{
		set: set,
		add: []otelmetric.AddOption{measurementOpt},
		rec: []otelmetric.RecordOption{measurementOpt},
	}
	c.entries[distinct] = entry
	return entry
}

// dedupeKeyValues collapses entries sharing a key in place, keeping the last
// value. The input must be sorted by key. In-place output stays behind the
// read index, so it is safe to alias the input slice.
func dedupeKeyValues(kvs []attribute.KeyValue) []attribute.KeyValue {
	out := kvs[:0]
	for i := range kvs {
		if len(out) > 0 && out[len(out)-1].Key == kvs[i].Key {
			out[len(out)-1] = kvs[i]
			continue
		}
		out = append(out, kvs[i])
	}
	return out
}
