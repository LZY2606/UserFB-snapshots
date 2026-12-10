package otlp

import (
	"math"

	"github.com/segmentio/stats/v5"
)

// defaultHistogramBounds is the OTLP-side counterpart of
// prometheus.DefaultBuckets, expressed in seconds. The two lists must stay
// identical: a histogram with no registered buckets gets these boundaries on
// both exporters, so p99 computed from either side's buckets is the same.
//
// time.Duration observations are converted to seconds before recording, which
// is why these second-scale bounds fit timing histograms without
// configuration, just like on the Prometheus side.
var defaultHistogramBounds = []float64{
	0.005,
	0.01,
	0.025,
	0.05,
	0.1,
	0.25,
	0.5,
	1.0,
	2.5,
	5.0,
	10.0,
}

// histogramBounds resolves the explicit bucket boundaries to advise when
// creating the OTel histogram instrument for measureName.fieldName.
//
// The global stats.Buckets registry is the single source of truth, read the
// same way the Prometheus handler reads it (including SetUnprefixed suffix
// matches), so a registration made via Engine.SetBuckets reaches both
// exporters. Boundary values go through the same value conversion as
// observations — durations in particular become seconds.
//
// A trailing +Inf boundary is dropped: the OTLP explicit-bucket histogram
// already carries an implicit overflow bucket, and feeding +Inf as an
// explicit bound is invalid for the SDK's monotonicity check. A registry
// miss falls back to defaultHistogramBounds.
func histogramBounds(measureName, fieldName string) []float64 {
	registered := stats.Buckets.Lookup(measureName, fieldName)
	if len(registered) == 0 {
		return defaultHistogramBounds
	}

	bounds := make([]float64, 0, len(registered))
	for _, v := range registered {
		bound := valueToFloat64(v)
		if math.IsInf(bound, 1) {
			// Implicit overflow bucket on the OTLP side; any +Inf must be the
			// final registered boundary, mirroring the Prometheus handler's trim.
			continue
		}
		bounds = append(bounds, bound)
	}
	if len(bounds) == 0 {
		return defaultHistogramBounds
	}
	return bounds
}
