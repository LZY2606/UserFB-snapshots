// Package histogram holds the bucket-resolution logic shared by the metric
// exporters, so that one histogram is bucketed identically whichever export
// carries it.
//
// It lives under internal/ rather than in the stats package because it is an
// implementation detail of the handlers: the registry, the fallback set, and
// the trimming rule are all part of how a handler reads a registration, not
// of the stats package's public surface.
package histogram

import (
	"math"

	"github.com/segmentio/stats/v5"
)

// Boundaries resolves the bucket boundaries a histogram should use, falling
// back to fallback when no registration applies.
//
// Handlers receive a fully-qualified measure name and a field name and used to
// resolve the registry on their own: Prometheus fell back to its DefaultBuckets
// on a miss, while the OTLP handler used the SDK's own defaults, so one
// histogram could have different boundaries on each export.
//
// Two details are shared here rather than left to each caller:
//
//   - registry selects the lookup. A nil registry means stats.Buckets, so a
//     handler with no registry of its own sees process-wide registrations.
//   - A trailing +Inf boundary is dropped. Ending a set with math.Inf(+1) is
//     the idiom every bucket set in httpstats, netstats and procstats uses,
//     and the exporters add the +Inf bucket themselves, so keeping it would
//     produce a duplicate.
//
// The returned slice is the registry's own, not a copy; callers must not
// modify it.
func Boundaries(registry stats.HistogramBuckets, measure, field string, fallback []stats.Value) []stats.Value {
	if registry == nil {
		registry = stats.Buckets
	}

	buckets := registry.Lookup(measure, field)
	if len(buckets) == 0 {
		buckets = fallback
	}

	// Trim after the fallback is applied, so a fallback ending in +Inf is
	// normalized the same way as a registration.
	if n := len(buckets); n > 0 && math.IsInf(ValueOf(buckets[n-1]), 1) {
		buckets = buckets[:n-1]
	}

	return buckets
}

// ValueOf converts a stats.Value to the float64 an exporter records it as.
// Durations become seconds, matching both exports.
func ValueOf(v stats.Value) float64 {
	switch v.Type() {
	case stats.Bool:
		if v.Bool() {
			return 1.0
		}
	case stats.Int:
		return float64(v.Int())
	case stats.Uint:
		return float64(v.Uint())
	case stats.Float:
		return v.Float()
	case stats.Duration:
		return v.Duration().Seconds()
	}
	return 0.0
}
