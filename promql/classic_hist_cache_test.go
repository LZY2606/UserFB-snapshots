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
	"testing"

	"github.com/prometheus/prometheus/model/histogram"
	"github.com/prometheus/prometheus/model/labels"
	"github.com/prometheus/prometheus/promql/parser"
	"github.com/stretchr/testify/require"
)

func floatValEqual(t *testing.T, want, got float64) {
	t.Helper()
	if math.IsNaN(want) || math.IsNaN(got) {
		require.True(t, math.IsNaN(want) && math.IsNaN(got), "NaN mismatch want=%v got=%v", want, got)
		return
	}
	require.InDelta(t, want, got, math.Max(1e-9, math.Abs(want)*1e-9))
}

// sampleVector builds a vector of classic bucket samples for one instance.
func bucketVec(inst string, les []string, vals []float64) Vector {
	v := make(Vector, 0, len(les))
	for i, le := range les {
		v = append(v, Sample{
			Metric: labels.FromStrings("__name__", "m_bucket", "job", "api", "instance", inst, "le", le),
			F:      vals[i],
		})
	}
	return v
}

func quantileArgs() parser.Expressions {
	return parser.Expressions{
		&parser.NumberLiteral{Val: 0.9},
		&parser.VectorSelector{},
	}
}

// referenceQuantile runs the uncached implementation on a fresh helper, which
// is what an instant query uses.
func referenceQuantile(t *testing.T, q float64, vec Vector) Vector {
	t.Helper()
	args := quantileArgs()
	args[0] = &parser.NumberLiteral{Val: q}
	enh := &EvalNodeHelper{Out: make(Vector, 0, len(vec)), Ts: 1000}
	got, _ := funcHistogramQuantile([]Vector{{{F: q}}, vec}, nil, args, enh)
	return got
}

func TestClassicHistCacheParityAcrossCases(t *testing.T) {
	les := []string{"0.1", "0.5", "1", "2.5", "+Inf"}
	args := quantileArgs()

	cases := []struct {
		name string
		les  []string
		vals []float64
	}{
		{"normal", les, []float64{10, 40, 70, 90, 100}},
		{"equivalent spellings", []string{"0.10", "0.5", "1e0", "2.5", "Inf"}, []float64{10, 40, 70, 90, 100}},
		{"duplicate bounds coalesce", []string{"0.1", "0.1", "1", "2.5", "+Inf"}, []float64{4, 6, 70, 90, 100}},
		{"non-monotonic counts", les, []float64{10, 40, 30, 90, 100}},
		{"NaN count", les, []float64{10, math.NaN(), 70, 90, 100}},
		{"zero observations", les, []float64{0, 0, 0, 0, 0}},
		{"negative bounds", []string{"-1", "-0.5", "0", "1", "+Inf"}, []float64{5, 10, 40, 80, 100}},
		{"missing Inf bucket", []string{"0.1", "0.5", "1", "2.5"}, []float64{10, 40, 70, 90}},
		{"bad le ignored", []string{"0.1", "0.5", "1", "2.5", "+Inf", "oops"}, []float64{10, 40, 70, 90, 100, 3}},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			vec := bucketVec("a", tc.les, tc.vals)
			for _, q := range []float64{-1, 0, 0.5, 0.9, 1, 2, math.NaN()} {
				want := referenceQuantile(t, q, vec)

				cachedEnh := &EvalNodeHelper{
					Out:       make(Vector, 0, len(vec)),
					Ts:        1000,
					multiStep: true,
				}
				got, annos := cachedEnh.cachedHistogramQuantile(q, vec, argsWithQ(args, q))

				// Warnings must match the uncached path too.
				refEnh := &EvalNodeHelper{Out: make(Vector, 0, len(vec)), Ts: 1000}
				_, refAnnos := funcHistogramQuantile([]Vector{{{F: q}}, vec}, nil, argsWithQ(args, q), refEnh)
				require.Equal(t, refAnnos, annos, "annotations differ for q=%v", q)

				require.Len(t, got, len(want), "q=%v", q)
				for i := range want {
					floatValEqual(t, want[i].F, got[i].F)
					require.True(t, labels.Equal(want[i].Metric, got[i].Metric), "label mismatch q=%v", q)
				}
			}
		})
	}
}

func argsWithQ(args parser.Expressions, q float64) parser.Expressions {
	out := make(parser.Expressions, len(args))
	copy(out, args)
	out[0] = &parser.NumberLiteral{Val: q}
	return out
}

func TestClassicHistCacheCrossStepReuseAndReorder(t *testing.T) {
	les := []string{"0.1", "0.5", "1", "2.5", "+Inf"}
	args := quantileArgs()
	enh := &EvalNodeHelper{Out: make(Vector, 0, 8), Ts: 1000, multiStep: true}

	step := func(stepTs int64, inst string, vals []float64, shuffle bool) {
		vec := bucketVec(inst, les, vals)
		if shuffle {
			vec[0], vec[3] = vec[3], vec[0]
			vec[1], vec[2] = vec[2], vec[1]
		}
		enh.Ts = stepTs
		enh.Out = enh.Out[:0]
		got := cachedEnhQuantile(enh, 0.9, vec, args)
		want := referenceQuantile(t, 0.9, vec)
		require.Len(t, got, len(want))
		for i := range want {
			floatValEqual(t, want[i].F, got[i].F)
			require.True(t, labels.Equal(want[i].Metric, got[i].Metric))
		}
	}

	// Several steps on the same instance exercise slot hits and permutation reuse.
	step(1000, "a", []float64{10, 40, 70, 90, 100}, false)
	step(2000, "a", []float64{12, 44, 72, 93, 105}, false)
	step(3000, "a", []float64{14, 48, 75, 96, 110}, false)
	// A different instance creates new groups; then a shuffled vector forces
	// slot-miss fallback while keeping the result identical.
	step(4000, "b", []float64{5, 20, 60, 80, 95}, false)
	step(5000, "b", []float64{6, 22, 63, 82, 99}, true)
	step(6000, "a", []float64{15, 49, 76, 97, 112}, false)
}

func cachedEnhQuantile(enh *EvalNodeHelper, q float64, vec Vector, args parser.Expressions) Vector {
	got, _ := enh.cachedHistogramQuantile(q, vec, argsWithQ(args, q))
	return got
}

func TestClassicHistCacheNativeConflictAndPassthrough(t *testing.T) {
	les := []string{"0.1", "0.5", "1", "2.5", "+Inf"}
	args := quantileArgs()
	enh := &EvalNodeHelper{Out: make(Vector, 0, 8), Ts: 1000, multiStep: true}

	fh := &histogram.FloatHistogram{
		Count: 10, Sum: 5,
		PositiveSpans:   []histogram.Span{{Offset: 0, Length: 2}},
		PositiveBuckets: []float64{6, 4},
	}
	nativeLabels := labels.FromStrings("__name__", "m_bucket", "job", "api", "instance", "a")

	// Step with a classic histogram and a conflicting native histogram: both
	// must be dropped.
	vec := bucketVec("a", les, []float64{10, 40, 70, 90, 100})
	vec = append(vec, Sample{Metric: nativeLabels, H: fh})
	enh.Out = enh.Out[:0]
	got := cachedEnhQuantile(enh, 0.9, vec, args)
	require.Empty(t, got, "conflicting classic and native histograms are both dropped")

	// Native-only histogram for another instance passes through.
	nativeOnly := Vector{{Metric: labels.FromStrings("__name__", "m_bucket", "job", "api", "instance", "n"), H: fh}}
	enh.Out = enh.Out[:0]
	got = cachedEnhQuantile(enh, 0.9, nativeOnly, args)
	want := referenceQuantile(t, 0.9, nativeOnly)
	require.Len(t, got, len(want))
	for i := range want {
		floatValEqual(t, want[i].F, got[i].F)
		require.True(t, labels.Equal(want[i].Metric, got[i].Metric))
	}

	// Next step without the native sample restores the classic group output.
	enh.Out = enh.Out[:0]
	classicOnly := bucketVec("a", les, []float64{10, 40, 70, 90, 100})
	got = cachedEnhQuantile(enh, 0.9, classicOnly, args)
	want = referenceQuantile(t, 0.9, classicOnly)
	require.Len(t, got, len(want))
	for i := range want {
		floatValEqual(t, want[i].F, got[i].F)
		require.True(t, labels.Equal(want[i].Metric, got[i].Metric))
	}
}

func TestFloatWinScanEvictsOnlyPairsOutsideWindow(t *testing.T) {
	// A reset pair at sequence e must remain counted while both its points are
	// still inside the window, i.e. when the window startSeq advances to e.
	s := &floatWinScan{}
	t.Cleanup(func() {
		putFPointSlice(s.win.buf)
		putWinEventSeqs(s.eventSeqs)
	})
	s.win.reset(nil)
	// Values dip at index 2, creating one reset pair (sequence 1: points 1->2).
	for i, f := range []float64{10, 20, 5, 30} {
		s.win.append(FPoint{T: int64((i + 1) * 1000), F: f}, 0, nil)
	}
	floats := s.win.activeSlice()
	from, to, ok := s.advance(floats)
	require.True(t, ok)
	require.Equal(t, 0, from)
	require.Equal(t, 3, to)
	for seq := from; seq < to; seq++ {
		i := seq - s.win.startSeq
		if floats[i+1].F < floats[i].F {
			s.appendEvent(seq)
		}
	}
	require.Equal(t, []int{1}, s.eventSeqs)

	// Slide the window so startSeq becomes 1: the reset pair (seq 1) is still
	// fully inside the window and must be retained.
	s.win.drop(1, nil)
	_, _, ok = s.advance(s.win.activeSlice())
	require.True(t, ok)
	require.Equal(t, 1, len(s.eventSeqs)-s.eventOff, "reset pair at startSeq must be retained")

	// Slide once more: the pair has now left the window.
	s.win.drop(1, nil)
	_, _, ok = s.advance(s.win.activeSlice())
	require.True(t, ok)
	require.Zero(t, len(s.eventSeqs)-s.eventOff, "reset pair past the window must be evicted")
}
