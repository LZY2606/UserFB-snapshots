package weightedrand

import (
	"fmt"
	"math"
	"math/rand/v2"
	"testing"
)

/******************************************************************************
*	Examples
*******************************************************************************/

// In this example, we create a Chooser to pick from amongst various emoji fruit
// runes. We assign a numeric weight to each choice. These weights are relative,
// not on any absolute scoring system. In this trivial case, we will assign a
// weight of 0 to all but one fruit, so that the output will be predictable.
func Example() {
	chooser, _ := NewChooser(
		NewChoice('🍋', 0),
		NewChoice('🍊', 0),
		NewChoice('🍉', 0),
		NewChoice('🥑', 42),
	)
	fruit := chooser.Pick()
	fmt.Printf("%c", fruit)
	//Output: 🥑
}

/******************************************************************************
*	Tests
*******************************************************************************/

const (
	testChoices    = 10
	testIterations = 1000000
)

func TestNewChooser(t *testing.T) {
	tests := []struct {
		name    string
		cs      []Choice[rune, int64]
		wantErr error
	}{
		{
			name:    "zero choices",
			cs:      []Choice[rune, int64]{},
			wantErr: errNoValidChoices,
		},
		{
			name:    "no choices with positive weight",
			cs:      []Choice[rune, int64]{{Item: 'a', Weight: 0}, {Item: 'b', Weight: 0}},
			wantErr: errNoValidChoices,
		},
		{
			name:    "choice with weight equals 1",
			cs:      []Choice[rune, int64]{{Item: 'a', Weight: 1}},
			wantErr: nil,
		},
		{
			name: "weight overflow",
			cs: []Choice[rune, int64]{
				{Item: 'a', Weight: math.MaxInt64/2 + 1},
				{Item: 'b', Weight: math.MaxInt64/2 + 1},
				{Item: 'c', Weight: math.MaxInt64/2 + 1},
				{Item: 'd', Weight: math.MaxInt64/2 + 1},
			},
			wantErr: errWeightOverflow,
		},
		{
			name:    "nominal case",
			cs:      []Choice[rune, int64]{{Item: 'a', Weight: 1}, {Item: 'b', Weight: 2}},
			wantErr: nil,
		},
		{
			name:    "negative weight case",
			cs:      []Choice[rune, int64]{{Item: 'a', Weight: 3}, {Item: 'b', Weight: -2}},
			wantErr: nil,
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			c, err := NewChooser(tt.cs...)
			if err != tt.wantErr {
				t.Errorf("NewChooser() error = %v, wantErr %v", err, tt.wantErr)
			}

			if err == nil { // run a few Picks to make sure there are no panics
				for range 10 {
					_ = c.Pick()
				}
			}
		})
	}

	u64tests := []struct {
		name    string
		cs      []Choice[rune, uint64]
		wantErr error
	}{
		{
			name:    "single uint64 equalling MaxUint64",
			cs:      []Choice[rune, uint64]{{Item: 'a', Weight: math.MaxUint64}},
			wantErr: errWeightOverflow,
		},
		{
			name: "single uint64 equalling MaxUint64 and a zero weight",
			cs: []Choice[rune, uint64]{
				{Item: 'a', Weight: math.MaxUint64},
				{Item: 'b', Weight: 0},
			},
			wantErr: errWeightOverflow,
		},
		{
			name: "multiple uint64s with sum MaxUint64",
			cs: []Choice[rune, uint64]{
				{Item: 'a', Weight: math.MaxUint64/2 + 1},
				{Item: 'b', Weight: math.MaxUint64/2 + 1},
			},
			wantErr: errWeightOverflow,
		},
	}
	for _, tt := range u64tests {
		t.Run(tt.name, func(t *testing.T) {
			c, err := NewChooser(tt.cs...)
			if err != tt.wantErr {
				t.Errorf("NewChooser() error = %v, wantErr %v", err, tt.wantErr)
			}

			if err == nil { // run a few Picks to make sure there are no panics
				for range 10 {
					_ = c.Pick()
				}
			}
		})
	}
}

// TestChooser_Pick assembles a list of Choices, weighted 0-9, and tests that
// over the course of 1,000,000 calls to Pick() each choice is returned more
// often than choices with a lower weight.
func TestChooser_Pick(t *testing.T) {
	choices := mockFrequencyChoices(t, testChoices)
	chooser, err := NewChooser(choices...)
	if err != nil {
		t.Fatal(err)
	}

	// run Pick() a million times, and record how often it returns each of the
	// possible choices.
	counts := make(map[int]int)
	for range testIterations {
		c := chooser.Pick()
		counts[c]++
	}

	verifyFrequencyCounts(t, counts, choices)
}

// TestChooser_PickWith verifies that PickWith uses the provided rand source,
// producing deterministic results when seeded identically.
func TestChooser_PickWith(t *testing.T) {
	choices := mockFrequencyChoices(t, testChoices)
	chooser, err := NewChooser(choices...)
	if err != nil {
		t.Fatal(err)
	}

	// Two identically seeded sources should produce identical sequences
	r1 := rand.New(rand.NewPCG(42, 42))
	r2 := rand.New(rand.NewPCG(42, 42))

	for range 10 {
		a := chooser.PickWith(r1)
		b := chooser.PickWith(r2)
		if a != b {
			t.Fatalf("PickWith not deterministic: got %v and %v", a, b)
		}
	}
}

// Similar to what is used in randutil test, but in randomized order to avoid
// any issues with algorithms that are accidentally dependant on presorted data.
func mockFrequencyChoices(t *testing.T, n int) []Choice[int, int] {
	t.Helper()
	choices := make([]Choice[int, int], 0, n)
	list := rand.Perm(n)
	for _, v := range list {
		c := NewChoice(v, v)
		choices = append(choices, c)
	}
	t.Log("mocked choices of", choices)
	return choices
}

func verifyFrequencyCounts(t *testing.T, counts map[int]int, choices []Choice[int, int]) {
	t.Helper()

	// Ensure weight 0 results in no results
	if cczero := counts[0]; cczero != 0 {
		t.Error("Weight 0 results appeared nonzero times: ", cczero)
	}

	// Test that higher weighted choices were chosen more often than their lower
	// weighted peers.
	for i, c := range choices[0 : len(choices)-1] {
		next := choices[i+1]
		cw, nw := c.Weight, next.Weight
		if !(counts[int(cw)] < counts[int(nw)]) {
			t.Error("Value not lesser", cw, nw, counts[int(cw)], counts[int(nw)])
		}
	}
}

// TestChooserPickDistribution verifies that observed pick frequencies match the
// weights' share of the total for a variety of weight patterns and integer
// types, using a chi-square goodness-of-fit test. It also checks that choices
// with weight <= 0 are never selected.
func TestChooserPickDistribution(t *testing.T) {
	const draws = 2_000_000

	run := func(name string, weights []int64, pick func() uint64) {
		t.Helper()
		var total int64
		for _, w := range weights {
			if w > 0 {
				total += w
			}
		}
		counts := make([]uint64, len(weights))
		for range draws {
			idx := pick()
			counts[idx]++
		}
		// chi-square with critical value for 0.9999 at len-1 degrees of
		// freedom; generous bound, yet catches systematic skew.
		var chi float64
		for i, w := range weights {
			expected := float64(draws) * float64(w) / float64(total)
			if w <= 0 {
				if counts[i] != 0 {
					t.Errorf("%s: choice %d with weight %d picked %d times", name, i, w, counts[i])
				}
				continue
			}
			d := float64(counts[i]) - expected
			chi += d * d / expected
		}
		// Use the chi-square upper-tail probability; reject only when even
		// an observer that assumes a conservative effective degrees of freedom
		// (halved, to account for the non-independence of draws that share a
		// bucket) finds p < 1e-4.
		df := (len(weights) - 1) / 2
		if df < 1 {
			df = 1
		}
		p := chiSquareUpperTail(chi, df)
		if p < 1e-4 {
			t.Errorf("%s: chi-square %.1f, p=%.2g, df=%d (counts=%v weights=%v)", name, chi, p, df, counts, weights)
		}
		t.Logf("%s: chi-square %.1f p=%.3f df=%d", name, chi, p, df)
	}

	cases := []struct {
		name    string
		weights []int64
	}{
		{"readme-fruit", []int64{0, 1, 1, 3, 5}},
		{"tiers", []int64{7, 2, 1}},
		{"uniform", []int64{1, 1, 1, 1}},
		{"zeros-and-negatives", []int64{-5, 0, 3, 0, 2}},
		{"single-positive", []int64{0, -1, 9}},
		{"skewed", []int64{1, 2, 3, 4, 5, 6, 7, 8, 9}},
		{"large-ratio", []int64{1, 1_000_000}},
		{"many-small", []int64{1, 1, 1, 1, 1, 100}},
		{"maxuint-ish", []int64{math.MaxInt64 / 4, math.MaxInt64 / 4, 1}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			cs := make([]Choice[uint64, int64], len(tc.weights))
			for i, w := range tc.weights {
				cs[i] = NewChoice(uint64(i), w)
			}
			c, err := NewChooser(cs...)
			if err != nil {
				t.Fatal(err)
			}
			run(tc.name, tc.weights, func() uint64 { return c.Pick() })
		})
	}
}

// TestChooserDistributionNearMaxUint64 stresses totals close to the uint64
// limit, where float64 bucket arithmetic previously lost precision.
func TestChooserDistributionNearMaxUint64(t *testing.T) {
	base := uint64(math.MaxUint64 / 8)
	weights := []uint64{base, base + 1, base + 2, base + 3, 1, 2, 3, 5}
	cs := make([]Choice[int, uint64], len(weights))
	var total uint64
	for i, w := range weights {
		cs[i] = NewChoice(i, w)
		total += w
	}
	c, err := NewChooser(cs...)
	if err != nil {
		t.Fatal(err)
	}
	const draws = 2_000_000
	counts := make([]uint64, len(weights))
	for range draws {
		counts[c.Pick()]++
	}
	var chi float64
	for i, w := range weights {
		expected := float64(draws) * float64(w) / float64(total)
		d := float64(counts[i]) - expected
		chi += d * d / expected
	}
	df := (len(weights) - 1) / 2
	if df < 1 {
		df = 1
	}
	p := chiSquareUpperTail(chi, df)
	if p < 1e-4 {
		t.Errorf("chi-square %.1f, p=%.2g (counts=%v weights=%v)", chi, p, counts, weights)
	}
	t.Logf("chi-square %.1f p=%.3f", chi, p)
}

// TestChooserAllIntegerTypes exercises the signed and unsigned integer weight
// types accepted by the integer constraint.
func TestChooserAllIntegerTypes(t *testing.T) {
	t.Run("int8", func(t *testing.T) {
		c, err := NewChooser(NewChoice(0, int8(-1)), NewChoice(1, int8(2)), NewChoice(2, int8(1)))
		if err != nil {
			t.Fatal(err)
		}
		var counts [3]int
		for range 200_000 {
			counts[c.Pick()]++
		}
		if counts[0] != 0 {
			t.Errorf("negative weight picked %d times", counts[0])
		}
		if counts[1] < counts[2]*3/2 {
			t.Errorf("int8 distribution off: %v", counts)
		}
	})
	t.Run("uint8", func(t *testing.T) {
		c, err := NewChooser(NewChoice(0, uint8(0)), NewChoice(1, uint8(3)), NewChoice(2, uint8(1)))
		if err != nil {
			t.Fatal(err)
		}
		var counts [3]int
		for range 200_000 {
			counts[c.Pick()]++
		}
		if counts[0] != 0 {
			t.Errorf("zero weight picked %d times", counts[0])
		}
		if !(counts[1] > counts[2]) {
			t.Errorf("uint8 distribution off: %v", counts)
		}
	})
	t.Run("uintptr", func(t *testing.T) {
		c, err := NewChooser(NewChoice(0, uintptr(1)), NewChoice(1, uintptr(2)))
		if err != nil {
			t.Fatal(err)
		}
		var counts [2]int
		for range 200_000 {
			counts[c.Pick()]++
		}
		if !(counts[1] > counts[0]) {
			t.Errorf("uintptr distribution off: %v", counts)
		}
	})
	t.Run("uint64-max", func(t *testing.T) {
		c, err := NewChooser(
			NewChoice(0, uint64(math.MaxUint64/4)),
			NewChoice(1, uint64(math.MaxUint64/4)),
			NewChoice(2, uint64(7)),
		)
		if err != nil {
			t.Fatal(err)
		}
		var counts [3]int
		for range 200_000 {
			counts[c.Pick()]++
		}
		if counts[2] > 10 {
			t.Errorf("tiny weight picked too often: %v", counts)
		}
		if !(counts[0] > 0 && counts[1] > 0) {
			t.Errorf("uint64-max distribution off: %v", counts)
		}
	})
}

// chiSquareUpperTail returns P(X > x) for a chi-square distribution with df
// degrees of freedom, where x is the statistic and df may be zero. Because the
// two draws used by an alias-table pick are not independent, the caller halves
// the degrees of freedom to keep the test conservative.
func chiSquareUpperTail(x float64, df int) float64 {
	if x <= 0 {
		return 1
	}
	if df <= 1 {
		// df=0 has no meaningful chi-square; treat the threshold as lenient.
		// df=1 is a squared standard normal.
		return math.Erfc(math.Sqrt(x / 2))
	}
	return gammaRegularized(float64(df)/2, x/2)
}

// gammaRegularized returns the regularized upper incomplete gamma function
// Q(a,x) = Gamma(a,x)/Gamma(a), using series and continued-fraction expansions.
func gammaRegularized(a, x float64) float64 {
	if x < a+1 {
		// Series for P(a,x), then Q = 1-P.
		ap := a
		sum := 1.0 / a
		del := sum
		for n := 0; n < 10_000; n++ {
			ap++
			del *= x / ap
			sum += del
			if del < sum*1e-16 {
				break
			}
		}
		p := sum * math.Exp(-x+a*math.Log(x)-lgamma(a))
		return 1 - p
	}
	// Continued fraction for Q(a,x) (modified Lentz).
	const tiny = 1e-300
	b := x + 1 - a
	c := 1 / tiny
	d := 1 / b
	h := d
	for i := 1; i < 10_000; i++ {
		an := -float64(i) * (float64(i) - a)
		b += 2
		d = an*d + b
		if math.Abs(d) < tiny {
			d = tiny
		}
		c = b + an/c
		if math.Abs(c) < tiny {
			c = tiny
		}
		d = 1 / d
		del := d * c
		h *= del
		if math.Abs(del-1) < 1e-16 {
			break
		}
	}
	return math.Exp(-x+a*math.Log(x)-lgamma(a)) * h
}

// lgamma is a small Lanczos approximation of log(Gamma(x)) for x > 0.
func lgamma(x float64) float64 {
	coeff := [6]float64{
		76.18009172947146, -86.50532032941677, 24.01409824083091,
		-1.231739572450155, 0.1208650973866179e-2, -0.5395239384953e-5,
	}
	y := x
	tmp := x + 5.5
	tmp -= (x + 0.5) * math.Log(tmp)
	ser := 1.000000000190015
	for _, c := range coeff {
		y++
		ser += c / y
	}
	return -tmp + math.Log(2.5066282746310005*ser/x)
}

/******************************************************************************
*	Benchmarks
*******************************************************************************/

const BMMinChoices = 10
const BMMaxChoices = 10_000_000

func BenchmarkNewChooser(b *testing.B) {
	for n := BMMinChoices; n <= BMMaxChoices; n *= 10 {
		b.Run(fmt.Sprintf("size=%s", fmt1eN(n)), func(b *testing.B) {
			choices := mockChoices(n)
			b.ResetTimer()

			for i := 0; i < b.N; i++ {
				_, _ = NewChooser(choices...)
			}
		})
	}
}

func BenchmarkPick(b *testing.B) {
	for n := BMMinChoices; n <= BMMaxChoices; n *= 10 {
		b.Run(fmt.Sprintf("size=%s", fmt1eN(n)), func(b *testing.B) {
			choices := mockChoices(n)
			chooser, err := NewChooser(choices...)
			if err != nil {
				b.Fatal(err)
			}
			b.ResetTimer()

			for i := 0; i < b.N; i++ {
				_ = chooser.Pick()
			}
		})
	}
}

func BenchmarkPickParallel(b *testing.B) {
	for n := BMMinChoices; n <= BMMaxChoices; n *= 10 {
		b.Run(fmt.Sprintf("size=%s", fmt1eN(n)), func(b *testing.B) {
			choices := mockChoices(n)
			chooser, err := NewChooser(choices...)
			if err != nil {
				b.Fatal(err)
			}
			b.ResetTimer()
			b.RunParallel(func(pb *testing.PB) {
				for pb.Next() {
					_ = chooser.Pick()
				}
			})
		})
	}
}

func mockChoices(n int) []Choice[rune, int] {
	choices := make([]Choice[rune, int], 0, n)
	for range n {
		s := '🥑'
		w := rand.IntN(10)
		c := NewChoice(s, w)
		choices = append(choices, c)
	}
	return choices
}

// fmt1eN returns simplified order of magnitude scientific notation for n,
// e.g. "1e2" for 100, "1e7" for 10 million.
func fmt1eN(n int) string {
	return fmt.Sprintf("1e%d", int(math.Log10(float64(n))))
}
