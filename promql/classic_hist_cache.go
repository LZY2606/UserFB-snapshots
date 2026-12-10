// Copyright The Prometheus Authors
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package promql

import (
	"math"
	"slices"
	"sort"
	"strconv"

	"github.com/prometheus/prometheus/model/labels"
	"github.com/prometheus/prometheus/promql/parser"
	"github.com/prometheus/prometheus/schema"
	"github.com/prometheus/prometheus/util/annotations"
)

// classicHistGroup caches everything that is invariant across evaluation
// steps for a single classic histogram, i.e. all le bucket series sharing the
// same label set apart from the le label. The buckets backing array is reused
// across steps and refilled by the caller.
type classicHistGroup struct {
	// baseLabels are the bucket labels with the le label removed, exactly as
	// resetHistograms would store them.
	baseLabels labels.Labels
	// outLabels is baseLabels after DropReserved(schema.IsMetadataLabel),
	// precomputed because it only depends on the label set.
	outLabels labels.Labels
	// buckets is refilled every step.
	buckets Buckets
	// sorted is scratch space holding buckets in ascending UpperBound order.
	sorted Buckets
	// order maps a sorted position to the index in buckets. It is reused while
	// it still correctly permutes the current bucket positions.
	order []int
	// permReady marks that order holds a computed ascending permutation.
	permReady bool
	// dup records whether order has adjacent equal upper bounds.
	dup bool
	// lastLen is the bucket count for which order/dup were last computed.
	lastLen int
	// orderStale is set when a step refills a bucket through a slot miss, so
	// positions may have shifted. A step made entirely of slot hits leaves the
	// cached ordering provably unchanged.
	orderStale bool
	// skipped marks a step where a native histogram conflicts with the
	// non-empty classic group; both are then dropped, mirroring resetHistograms.
	skipped bool
}

// fullLabelEntry maps a bucket series' full label set (including le) to the
// group it belongs to.
type fullLabelEntry struct {
	src labels.Labels
	g   *classicHistGroup
}

// classicHistCache memoizes classic histogram grouping across range-query
// steps. The set of bucket series and their labels are stable between steps,
// so the label hashing, le parsing, signature encoding and output-label
// construction performed by resetHistograms only need to happen when a
// previously unseen series appears.
type classicHistCache struct {
	// groups holds all known groups keyed by their base-label signature.
	groups map[uint64][]*classicHistGroup
	// order preserves group creation order, which matches the order in which
	// groups are first encountered in the input vector.
	order []*classicHistGroup
	// byFullHash maps the full label-set hash of every known bucket (or native
	// histogram) series to its entry.
	byFullHash map[uint64][]fullLabelEntry
	// slots memoize per input-vector-position metadata. The gathered input
	// vector visits the underlying matrix series in a stable order across
	// steps, so a slot whose labels still match needs no hashing or map
	// lookup on later steps.
	slots []slotEntry
	// nativeBuf is reused across steps to avoid per-step allocations.
	nativeBuf []nativeSampleEntry
	// leBounds memoizes strconv.ParseFloat results for distinct le values.
	leBounds map[string]leBound
	// hashBuf is reusable scratch space for HashWithoutLabels.
	hashBuf []byte
}

// slotEntry caches the resolution of one input-vector position across steps.
type slotEntry struct {
	// metric is the label set the slot was populated from; equality with the
	// current sample's labels validates the cached resolution.
	metric labels.Labels
	// g is the classic group this position belongs to (nil for bad le or
	// native histogram samples).
	g *classicHistGroup
	// bound is the parsed le upper bound.
	bound float64
	// badLE marks an unparsable le label.
	badLE bool
}

type leBound struct {
	bound float64
	ok    bool
}

func newClassicHistCache(expectedGroups int) *classicHistCache {
	// Classic histograms typically have a dozen or so buckets per group.
	const typicalBucketsPerGroup = 16
	return &classicHistCache{
		groups:     make(map[uint64][]*classicHistGroup, expectedGroups),
		byFullHash: make(map[uint64][]fullLabelEntry, expectedGroups*typicalBucketsPerGroup),
		leBounds:   make(map[string]leBound, 16),
	}
}

// beginStep resets per-step state while retaining all cached label metadata.
func (c *classicHistCache) beginStep() {
	for _, g := range c.order {
		g.buckets = g.buckets[:0]
		g.skipped = false
		g.orderStale = false
	}
}

// parseLE returns the parsed le bound, caching the result per distinct string
// so equivalent spellings ("0.10"/"0.1", "1e0"/"1", "Inf"/"+Inf") are parsed
// at most once and unparsable values are remembered as failures.
func (c *classicHistCache) parseLE(le string) (float64, bool) {
	if b, ok := c.leBounds[le]; ok {
		return b.bound, b.ok
	}
	bound, err := strconv.ParseFloat(le, 64)
	b := leBound{bound: bound, ok: err == nil && !math.IsNaN(bound)}
	c.leBounds[le] = b
	return b.bound, b.ok
}

// groupForBucket returns the group for a classic bucket sample, creating it on
// first encounter, and appends the bucket value. The provided upperBound is
// assumed to have been parsed successfully already.
func (c *classicHistCache) groupForBucket(metric labels.Labels, upperBound, value float64, enableDelayedNameRemoval bool) *classicHistGroup {
	fullHash := metric.Hash()
	for _, e := range c.byFullHash[fullHash] {
		if labels.Equal(e.src, metric) {
			e.g.buckets = append(e.g.buckets, Bucket{UpperBound: upperBound, Count: value})
			return e.g
		}
	}

	baseLabels := labels.NewBuilder(metric).Del(excludedLabels...).Labels()
	var sig uint64
	sig, c.hashBuf = baseLabels.HashWithoutLabels(c.hashBuf, excludedLabels...)
	var g *classicHistGroup
	for _, candidate := range c.groups[sig] {
		// HashWithoutLabels is collision-resistant but not unique; confirm equality.
		if labels.Equal(candidate.baseLabels, baseLabels) {
			g = candidate
			break
		}
	}
	if g == nil {
		outLabels := baseLabels
		if !enableDelayedNameRemoval {
			outLabels = baseLabels.DropReserved(schema.IsMetadataLabel)
		}
		g = &classicHistGroup{
			baseLabels: baseLabels,
			outLabels:  outLabels,
			buckets:    make(Buckets, 0, 16),
		}
		c.groups[sig] = append(c.groups[sig], g)
		c.order = append(c.order, g)
	}
	g.buckets = append(g.buckets, Bucket{UpperBound: upperBound, Count: value})
	c.byFullHash[fullHash] = append(c.byFullHash[fullHash], fullLabelEntry{src: metric, g: g})
	return g
}

// groupForNative returns the group whose base labels equal the given native
// histogram sample's labels, or nil if there is no matching classic histogram.
func (c *classicHistCache) groupForNative(metric labels.Labels) *classicHistGroup {
	var sig uint64
	sig, c.hashBuf = metric.HashWithoutLabels(c.hashBuf, excludedLabels...)
	for _, g := range c.groups[sig] {
		if labels.Equal(g.baseLabels, metric) {
			return g
		}
	}
	return nil
}

// nativeSampleEntry pairs a native histogram sample with the classic group it
// would conflict with (nil if none). A conflict only takes effect when the
// group still has buckets at the current step, matching resetHistograms.
type nativeSampleEntry struct {
	sample   Sample
	conflict *classicHistGroup
}

// groupStep refills the cached groups from one step's input vector. It returns
// the native histogram samples (with their conflict markers) and bad-bucket-
// label warnings. The returned grouping is identical to what resetHistograms
// produces, including equivalent le spellings being coalesced.
func (c *classicHistCache) groupStep(inVec Vector, arg parser.Expr, enableDelayedNameRemoval bool) ([]nativeSampleEntry, annotations.Annotations) {
	var annos annotations.Annotations
	c.beginStep()
	if len(c.slots) < len(inVec) {
		c.slots = append(c.slots, make([]slotEntry, len(inVec)-len(c.slots))...)
	}

	// First pass: refill all classic histogram groups, mirroring the order in
	// which resetHistograms encounters the bucket samples.
	stepHasNative := false
	for i, sample := range inVec {
		if sample.H != nil {
			stepHasNative = true
			continue
		}
		slot := &c.slots[i]
		if labels.Equal(slot.metric, sample.Metric) {
			if !slot.badLE {
				slot.g.buckets = append(slot.g.buckets, Bucket{UpperBound: slot.bound, Count: sample.F})
			}
			continue
		}

		bucketLabel := sample.Metric.Get(labels.BucketLabel)
		upperBound, ok := c.parseLE(bucketLabel)
		if !ok {
			if enableDelayedNameRemoval {
				annos.Add(annotations.NewBadBucketLabelWarning(sample.Metric.Get(labels.MetricName), bucketLabel, arg.PositionRange()))
			} else {
				annos.Add(annotations.NewBadBucketLabelWarning("", bucketLabel, arg.PositionRange()))
			}
			*slot = slotEntry{metric: sample.Metric, badLE: true}
			continue
		}
		g := c.groupForBucket(sample.Metric, upperBound, sample.F, enableDelayedNameRemoval)
		g.orderStale = true
		*slot = slotEntry{metric: sample.Metric, g: g, bound: upperBound}
	}

	// Second pass: resolve native histogram conflicts against the fully built
	// classic groups, so vector ordering cannot change the result. Pure-classic
	// inputs skip it entirely.
	c.nativeBuf = c.nativeBuf[:0]
	if stepHasNative {
		for _, sample := range inVec {
			if sample.H == nil {
				continue
			}
			c.nativeBuf = append(c.nativeBuf, nativeSampleEntry{sample: sample, conflict: c.groupForNative(sample.Metric)})
		}
	}
	return c.nativeBuf, annos
}

// quantile computes the classic histogram quantile for this group, reusing
// the ascending-bucket permutation while the set of upper bounds is unchanged.
// It is semantically identical to BucketQuantile(g.buckets, q), including
// coalescing duplicate bounds and forcing monotonic bucket counts.
func (g *classicHistGroup) quantile(q float64) (float64, bool, bool, float64, float64, float64) {
	var (
		forcedMonotonic, fixedPrecision bool
		minBucket, maxBucket, maxDiff   float64
	)
	n := len(g.buckets)
	if cap(g.sorted) < n {
		g.sorted = make(Buckets, n)
		g.order = make([]int, n)
		g.permReady = false
		g.orderStale = true
	} else {
		g.sorted = g.sorted[:n]
		g.order = g.order[:n]
	}

	// Reuse the cached permutation when this step was built entirely from slot
	// hits, which preserves both bucket positions and bounds. Otherwise validate
	// (and recompute if needed) so reordered or newly appearing buckets stay correct.
	valid, dup := false, false
	if g.permReady && g.lastLen == n && !g.orderStale {
		valid, dup = true, g.dup
	} else if g.permReady && len(g.order) == n {
		valid, dup = g.validatePermutation()
	}
	if !valid {
		for i := range g.buckets {
			g.order[i] = i
		}
		slices.SortFunc(g.order, func(a, b int) int {
			return cmpBound(g.buckets[a].UpperBound, g.buckets[b].UpperBound)
		})
		g.permReady = true
		dup = g.permutationHasDup()
	}
	g.lastLen, g.dup = n, dup
	for i, idx := range g.order {
		g.sorted[i] = g.buckets[idx]
	}

	if !math.IsInf(g.sorted[n-1].UpperBound, +1) {
		return math.NaN(), forcedMonotonic, fixedPrecision, minBucket, maxBucket, maxDiff
	}

	// coalesceBuckets only merges adjacent equal bounds; skip it when the
	// ordering has no duplicates.
	if dup {
		g.sorted = coalesceBuckets(g.sorted)
	}
	forcedMonotonic, fixedPrecision, minBucket, maxBucket, maxDiff = ensureMonotonicAndIgnoreSmallDeltas(g.sorted, smallDeltaTolerance)

	if len(g.sorted) < 2 {
		return math.NaN(), forcedMonotonic, fixedPrecision, minBucket, maxBucket, maxDiff
	}
	observations := g.sorted[len(g.sorted)-1].Count
	if observations == 0 {
		return math.NaN(), forcedMonotonic, fixedPrecision, minBucket, maxBucket, maxDiff
	}
	rank := q * observations
	b := sort.Search(len(g.sorted)-1, func(i int) bool { return g.sorted[i].Count >= rank })

	var quantile float64
	switch {
	case b == len(g.sorted)-1:
		quantile = g.sorted[len(g.sorted)-2].UpperBound
	case b == 0 && g.sorted[0].UpperBound <= 0:
		quantile = g.sorted[0].UpperBound
	default:
		var (
			bucketStart float64
			bucketEnd   = g.sorted[b].UpperBound
			count       = g.sorted[b].Count
		)
		if b > 0 {
			bucketStart = g.sorted[b-1].UpperBound
			count -= g.sorted[b-1].Count
			rank -= g.sorted[b-1].Count
		}
		quantile = bucketStart + (bucketEnd-bucketStart)*(rank/count)
	}
	return quantile, forcedMonotonic, fixedPrecision, minBucket, maxBucket, maxDiff
}

// validatePermutation reports whether the cached permutation is in range and
// maps the current bucket positions to non-decreasing upper bounds, and
// whether any adjacent mapped bounds are equal.
func (g *classicHistGroup) validatePermutation() (valid, dup bool) {
	prev := math.Inf(-1)
	for _, idx := range g.order {
		if idx < 0 || idx >= len(g.buckets) {
			return false, false
		}
		bound := g.buckets[idx].UpperBound
		if bound < prev {
			return false, false
		}
		if bound == prev {
			dup = true
		}
		prev = bound
	}
	return true, dup
}

// permutationHasDup reports whether the freshly computed ordering contains
// adjacent equal upper bounds.
func (g *classicHistGroup) permutationHasDup() bool {
	for i := 1; i < len(g.order); i++ {
		if g.buckets[g.order[i]].UpperBound == g.buckets[g.order[i-1]].UpperBound {
			return true
		}
	}
	return false
}

// cmpBound orders two finite or infinite histogram bounds like BucketQuantile.
func cmpBound(a, b float64) int {
	if a < b {
		return -1
	}
	if a > b {
		return 1
	}
	return 0
}

// mixedWarning emits the classic/native histogram conflict warning using the
// same metric-name rule as resetHistograms.
func mixedWarning(metric labels.Labels, arg parser.Expr, enableDelayedNameRemoval bool) error {
	if enableDelayedNameRemoval {
		return annotations.NewMixedClassicNativeHistogramsWarning(metric.Get(labels.MetricName), arg.PositionRange())
	}
	return annotations.NewMixedClassicNativeHistogramsWarning("", arg.PositionRange())
}

// cachedHistogramQuantile mirrors funcHistogramQuantile using the cross-step
// classic histogram cache. The values, output label sets and annotations are
// identical; only the per-step label parsing and grouping are memoized.
func (enh *EvalNodeHelper) cachedHistogramQuantile(q float64, inVec Vector, args parser.Expressions) (Vector, annotations.Annotations) {
	var annos annotations.Annotations
	if err := validateQuantile(q, args[0]); err != nil {
		annos.Add(err)
	}
	c := enh.classicHistCache
	if c == nil {
		c = newClassicHistCache(len(inVec) / 8)
		enh.classicHistCache = c
	}
	native, groupAnnos := c.groupStep(inVec, args[1], enh.enableDelayedNameRemoval)
	annos.Merge(groupAnnos)

	// Native histograms, skipping (and suppressing the classic group for) those
	// conflicting with a classic histogram that has buckets at this step.
	for _, ne := range native {
		if ne.conflict != nil && len(ne.conflict.buckets) > 0 {
			ne.conflict.skipped = true
			annos.Add(mixedWarning(ne.sample.Metric, args[1], enh.enableDelayedNameRemoval))
			continue
		}
		metric := ne.sample.Metric
		if !enh.enableDelayedNameRemoval {
			metric = metric.DropReserved(schema.IsMetadataLabel)
		}
		hq, hqAnnos := HistogramQuantile(q, ne.sample.H, getMetricName(metric), args[1].PositionRange())
		annos.Merge(hqAnnos)
		enh.Out = append(enh.Out, Sample{Metric: metric, F: hq, DropName: true})
	}

	// Classic histograms.
	for _, g := range c.order {
		if len(g.buckets) == 0 || g.skipped {
			continue
		}
		// Delegate edge cases (NaN/out-of-range quantile) to the canonical
		// implementation, which short-circuits before touching the buckets.
		var quantile float64
		var forcedMonotonicity bool
		var minBucket, maxBucket, maxDiff float64
		if math.IsNaN(q) || q < 0 || q > 1 {
			// BucketQuantile sorts its argument in place; the refill on the next
			// step restores canonical positions, but force revalidation anyway.
			g.orderStale = true
			quantile, forcedMonotonicity, _, minBucket, maxBucket, maxDiff = BucketQuantile(q, g.buckets)
		} else {
			quantile, forcedMonotonicity, _, minBucket, maxBucket, maxDiff = g.quantile(q)
		}
		if forcedMonotonicity {
			metricName := ""
			if enh.enableDelayedNameRemoval {
				metricName = getMetricName(g.baseLabels)
			}
			annos.Add(annotations.NewHistogramQuantileForcedMonotonicityInfo(metricName, args[1].PositionRange(), enh.Ts, minBucket, maxBucket, maxDiff))
		}
		enh.Out = append(enh.Out, Sample{Metric: g.outLabels, F: quantile, DropName: true})
	}
	return enh.Out, annos
}

// cachedHistogramFraction mirrors funcHistogramFraction using the cross-step
// classic histogram cache.
func (enh *EvalNodeHelper) cachedHistogramFraction(lower, upper float64, inVec Vector, args parser.Expressions) (Vector, annotations.Annotations) {
	var annos annotations.Annotations
	c := enh.classicHistCache
	if c == nil {
		c = newClassicHistCache(len(inVec) / 8)
		enh.classicHistCache = c
	}
	native, groupAnnos := c.groupStep(inVec, args[2], enh.enableDelayedNameRemoval)
	annos.Merge(groupAnnos)

	for _, ne := range native {
		if ne.conflict != nil && len(ne.conflict.buckets) > 0 {
			ne.conflict.skipped = true
			annos.Add(mixedWarning(ne.sample.Metric, args[2], enh.enableDelayedNameRemoval))
			continue
		}
		metric := ne.sample.Metric
		if !enh.enableDelayedNameRemoval {
			metric = metric.DropReserved(schema.IsMetadataLabel)
		}
		hf, hfAnnos := HistogramFraction(lower, upper, ne.sample.H, getMetricName(metric), args[2].PositionRange())
		annos.Merge(hfAnnos)
		enh.Out = append(enh.Out, Sample{Metric: metric, F: hf, DropName: true})
	}

	for _, g := range c.order {
		if len(g.buckets) == 0 || g.skipped {
			continue
		}
		// BucketFraction sorts its argument in place; force revalidation next step.
		g.orderStale = true
		enh.Out = append(enh.Out, Sample{
			Metric:   g.outLabels,
			F:        BucketFraction(lower, upper, g.buckets),
			DropName: true,
		})
	}
	return enh.Out, annos
}
