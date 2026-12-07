/*
Copyright 2014 Google Inc. All rights reserved.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/

package fuzz

import (
	"encoding/json"
	"math/rand"
	"reflect"
	"regexp"
	"sort"
	"testing"

	"github.com/google/gofuzz/task_support/taskcheck"
)

// bcInner is reached both directly and through a nested fixed-size array.
type bcInner struct {
	N    int
	Tags []string
}

// bcOuter exercises struct fields, pointers, nested arrays and maps in one
// small, reviewable shape.
type bcOuter struct {
	Label string
	P     *bcInner
	Items [2]bcInner
	M     map[string]int
}

// bcPlan is the fixed coverage plan used against bcOuter.
func bcPlan() []Obligation {
	return []Obligation{
		// Closed integer interval: both ends and the midpoint.
		{Path: "Items.*.N", Kind: CoverageIntRange, Min: 10, Max: 30},
		// Collection nil / empty / exactly one, repeated elements share one
		// obligation because the path uses the "*" wildcard.
		{Path: "Items.*.Tags", Kind: CoverageCollectionNil},
		{Path: "Items.*.Tags", Kind: CoverageCollectionEmpty},
		{Path: "Items.*.Tags", Kind: CoverageCollectionLenOne},
		// Pointer nil / non-nil.
		{Path: "P", Kind: CoveragePointerNil},
		{Path: "P", Kind: CoveragePointerNotNil},
		// Map collection shapes; map keys never appear in a path.
		{Path: "M", Kind: CoverageCollectionNil},
		{Path: "M", Kind: CoverageCollectionEmpty},
		{Path: "M", Kind: CoverageCollectionLenOne},
		// Obligations on a map only apply to its values.
		{Path: "M.{}", Kind: CoverageIntRange, Min: 1, Max: 3},
	}
}

// statusOf finds one obligation result by path and kind.
func statusOf(r CoverageReport, path string, kind CoverageKind) ObligationResult {
	for _, res := range r.Results {
		if res.Obligation.Path == path && res.Obligation.Kind == kind {
			return res
		}
	}
	return ObligationResult{Status: -1}
}

// TestBoundaryCoverage is the regression for explicit, opt-in boundary
// coverage. Every assertion runs through taskcheck so the harness can verify
// that real checks executed and the body returned normally.
func TestBoundaryCoverage(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const seed = int64(20261208)
		const budget = 30

		// --- Section 1: nested arrays, all obligation kinds, round trip -----
		f := NewWithSeed(seed).NilChance(0.2).NumElements(1, 3)
		plan := f.EnableCoverage(bcPlan(), budget)

		// Independent, test-side observations of what the property function
		// actually received; the plan must agree with these rather than with
		// generation-time callbacks.
		seenN := map[int]bool{}
		seenTags := map[string]bool{} // "nil", "empty", "one", "many"
		seenPtr := map[string]bool{}  // "nil", "set"
		seenMap := map[string]bool{}
		seenMapVal := map[int]bool{}
		roundTrips := 0

		var obj bcOuter
		for i := 0; i < budget; i++ {
			f.Fuzz(&obj)

			// Property under test: legal config values survive a JSON round
			// trip unchanged.
			data, err := json.Marshal(&obj)
			c.Check(err == nil, "round %d: marshal failed: %v", i, err)
			var decoded bcOuter
			err = json.Unmarshal(data, &decoded)
			c.Check(err == nil, "round %d: unmarshal failed: %v", i, err)
			c.Check(reflect.DeepEqual(obj, decoded),
				"round %d: JSON round trip changed the object: %#v vs %#v", i, obj, decoded)
			roundTrips++

			for _, item := range obj.Items {
				seenN[item.N] = true
				switch {
				case item.Tags == nil:
					seenTags["nil"] = true
				case len(item.Tags) == 0:
					seenTags["empty"] = true
				case len(item.Tags) == 1:
					seenTags["one"] = true
				default:
					seenTags["many"] = true
				}
			}
			if obj.P == nil {
				seenPtr["nil"] = true
			} else {
				seenPtr["set"] = true
			}
			switch {
			case obj.M == nil:
				seenMap["nil"] = true
			case len(obj.M) == 0:
				seenMap["empty"] = true
			case len(obj.M) == 1:
				seenMap["one"] = true
			default:
				seenMap["many"] = true
			}
			for _, v := range obj.M {
				seenMapVal[v] = true
			}
		}

		report := plan.Report()
		t.Logf("\n%s", report)
		c.Check(report.Seed == seed, "report seed = %d, want %d", report.Seed, seed)
		c.Check(report.Budget == budget, "report budget = %d, want %d", report.Budget, budget)
		c.Check(report.Rounds == budget, "report rounds = %d, want %d", report.Rounds, budget)
		c.Check(report.Draws > 0, "report should count random draws, got %d", report.Draws)
		c.Check(report.Satisfied, "plan should be satisfied within budget:\n%s", report)
		// One result per declared obligation: wildcard elements never split
		// an obligation into per-element entries.
		c.Check(len(report.Results) == len(bcPlan()),
			"got %d results for %d obligations", len(report.Results), len(bcPlan()))

		// The plan's verdict must match what the property function observed.
		c.Check(seenN[10] && seenN[20] && seenN[30],
			"property function saw N values %v, want min/mid/max 10/20/30", sortedInts(seenN))
		c.Check(seenTags["nil"] && seenTags["empty"] && seenTags["one"],
			"property function saw Tags shapes %v, want nil/empty/one", sortedStrings(seenTags))
		c.Check(seenPtr["nil"] && seenPtr["set"],
			"property function saw P shapes %v, want nil and non-nil", sortedStrings(seenPtr))
		c.Check(seenMap["nil"] && seenMap["empty"] && seenMap["one"],
			"property function saw M shapes %v, want nil/empty/one", sortedStrings(seenMap))
		c.Check(seenMapVal[1] && seenMapVal[2] && seenMapVal[3],
			"property function saw map values %v, want 1/2/3", sortedInts(seenMapVal))
		c.Check(roundTrips == budget, "expected %d round trips, got %d", budget, roundTrips)

		for _, res := range report.Results {
			c.Check(res.Status == StatusSatisfied,
				"obligation %s %s not satisfied: %s",
				res.Obligation.Path, res.Obligation.Kind, res.Status)
		}

		// --- Section 2: custom generators are credited by final value ------
		type customStruct struct {
			V int
			S *string
		}
		cf := NewWithSeed(seed+1).Funcs(
			func(v *int, c Continue) { *v = 42 },
			func(s *string, c Continue) { *s = "fixed" },
		)
		cplan := cf.EnableCoverage([]Obligation{
			{Path: "V", Kind: CoverageIntRange, Min: 0, Max: 10}, // mid 5
			{Path: "S", Kind: CoveragePointerNil},
			{Path: "S", Kind: CoveragePointerNotNil},
		}, 5)
		var co customStruct
		for i := 0; i < 5; i++ {
			cf.Fuzz(&co)
			// The property function always sees the generator's final value.
			c.Check(co.V == 42, "custom int generator left %d, want 42", co.V)
			c.Check(co.S != nil && *co.S == "fixed", "custom string generator left %#v", co.S)
		}
		cr := cplan.Report()
		t.Logf("\n%s", cr)
		vRes := statusOf(cr, "V", CoverageIntRange)
		c.Check(vRes.Status == StatusReachedNotMet && vRes.Note == "",
			"custom int field should be reached but never hit targets, got %s note=%q",
			vRes.Status, vRes.Note)
		c.Check(len(vRes.Missing) == 3, "want three missing int boundaries, got %v", vRes.Missing)
		nilRes := statusOf(cr, "S", CoveragePointerNil)
		c.Check(nilRes.Status == StatusReachedNotMet,
			"always-allocated pointer cannot satisfy nil obligation, got %s", nilRes.Status)
		notNilRes := statusOf(cr, "S", CoveragePointerNotNil)
		c.Check(notNilRes.Status == StatusSatisfied,
			"always-allocated pointer should satisfy non-nil obligation, got %s", notNilRes.Status)

		// A custom generator that replaces a whole collection subtree is
		// credited from the slice it finally installs: steering must not
		// override its length, and its elements are accounted as placed.
		type collectionStruct struct {
			V []int
		}
		colf := NewWithSeed(seed + 9).Funcs(
			func(v *[]int, c Continue) { *v = []int{99, 99} },
		)
		colPlan := colf.EnableCoverage([]Obligation{
			{Path: "V", Kind: CoverageCollectionNil},
			{Path: "V", Kind: CoverageCollectionEmpty},
			{Path: "V", Kind: CoverageCollectionLenOne},
			{Path: "V.*", Kind: CoverageIntRange, Min: 0, Max: 2},
		}, 5)
		var co2 collectionStruct
		for i := 0; i < 5; i++ {
			colf.Fuzz(&co2)
			c.Check(len(co2.V) == 2 && co2.V[0] == 99 && co2.V[1] == 99,
				"custom collection generator output changed: %#v", co2.V)
		}
		colr := colPlan.Report()
		for _, kind := range []CoverageKind{
			CoverageCollectionNil, CoverageCollectionEmpty, CoverageCollectionLenOne,
		} {
			c.Check(statusOf(colr, "V", kind).Status == StatusReachedNotMet,
				"fixed len-2 custom slice cannot satisfy %s", kind)
		}
		elemRes := statusOf(colr, "V.*", CoverageIntRange)
		c.Check(elemRes.Status == StatusReachedNotMet && len(elemRes.Missing) == 3,
			"custom slice elements (99) cannot reach 0..2, got %s %v",
			elemRes.Status, elemRes.Missing)

		// --- Section 3: exhausted budget and unreachable paths --------------
		type budgetStruct struct {
			P *bcInner
		}
		bf := NewWithSeed(seed + 2)
		bplan := bf.EnableCoverage([]Obligation{
			{Path: "P", Kind: CoveragePointerNil},
			{Path: "P", Kind: CoveragePointerNotNil},
			{Path: "P.N", Kind: CoverageIntRange, Min: 1, Max: 3},
			{Path: "Ghost", Kind: CoveragePointerNil}, // field does not exist
		}, 1)
		var bo budgetStruct
		bf.Fuzz(&bo)
		br := bplan.Report()
		t.Logf("\n%s", br)
		c.Check(!br.Satisfied, "one-round budget cannot satisfy a two-value plan")
		c.Check(statusOf(br, "P", CoveragePointerNil).Status == StatusSatisfied,
			"first forced round should make P nil")
		c.Check(statusOf(br, "P", CoveragePointerNotNil).Status == StatusReachedNotMet,
			"non-nil was reachable but never seen within budget")
		// Parent pointer stayed nil: the child field cannot be settled.
		c.Check(bo.P == nil, "expected forced nil parent, got %#v", bo.P)
		c.Check(statusOf(br, "P.N", CoverageIntRange).Status == StatusNeverReached,
			"child of a nil parent must be never reached")
		c.Check(statusOf(br, "Ghost", CoveragePointerNil).Status == StatusNeverReached,
			"missing field must be never reached")

		// Rounds after the budget still fuzz normally but cannot move the
		// verdict; no per-round objects are retained.
		for i := 0; i < 3; i++ {
			bf.Fuzz(&bo)
		}
		br2 := bplan.Report()
		c.Check(br2.Rounds == 4, "round counter = %d, want 4", br2.Rounds)
		for i := range br.Results {
			c.Check(br.Results[i].Status == br2.Results[i].Status,
				"verdict changed after budget exhaustion for %s", br.Results[i].Obligation.Path)
		}

		// --- Section 4: enabling coverage keeps the random sequence ---------
		unrelated := []Obligation{{Path: "Unrelated", Kind: CoveragePointerNil}}
		plain := NewWithSeed(seed)
		steered := NewWithSeed(seed)
		splan := steered.EnableCoverage(unrelated, 50)
		var pa, pb bcOuter
		allEqual := true
		for i := 0; i < 10; i++ {
			plain.Fuzz(&pa)
			steered.Fuzz(&pb)
			if !reflect.DeepEqual(pa, pb) {
				allEqual = false
			}
		}
		c.Check(allEqual, "coverage mode altered the random sequence for ungoverned fields")
		sr := splan.Report()
		c.Check(sr.Draws > 0 && sr.Seed == seed, "steered report not reviewable: %+v", sr)
		c.Check(statusOf(sr, "Unrelated", CoveragePointerNil).Status == StatusNeverReached,
			"ungoverned plan entry must be never reached")

		// Disabling coverage mid-run leaves the source stream untouched.
		disabled := NewWithSeed(seed)
		dplan := disabled.EnableCoverage(unrelated, 1)
		reference := NewWithSeed(seed)
		var da, db bcOuter
		disabled.Fuzz(&da)
		reference.Fuzz(&db)
		disabled.DisableCoverage()
		disabled.Fuzz(&da)
		reference.Fuzz(&db)
		c.Check(reflect.DeepEqual(da, db),
			"DisableCoverage changed the random sequence: %#v vs %#v", da, db)
		c.Check(dplan.Report().Rounds == 1, "disabled plan keeps its last round count")

		// Two enabled fuzzers with the same seed produce the same stream.
		ea := NewWithSeed(seed)
		eb := NewWithSeed(seed)
		ea.EnableCoverage(bcPlan(), 5)
		eb.EnableCoverage(bcPlan(), 5)
		var oa, ob bcOuter
		streamEqual := true
		for i := 0; i < 5; i++ {
			ea.Fuzz(&oa)
			eb.Fuzz(&ob)
			if !reflect.DeepEqual(oa, ob) {
				streamEqual = false
			}
		}
		c.Check(streamEqual, "same seed did not reproduce the same coverage run")

		// --- Section 5: existing knobs keep working alongside coverage ------
		// MaxDepth still truncates recursion.
		type recS struct{ S *recS }
		rf := NewWithSeed(seed + 3).NilChance(0).MaxDepth(1)
		rplan := rf.EnableCoverage([]Obligation{
			{Path: "S", Kind: CoveragePointerNotNil},
		}, 3)
		var ro recS
		for i := 0; i < 3; i++ {
			rf.Fuzz(&ro)
			c.Check(ro.S == nil, "MaxDepth(1) should leave S nil, got %#v", ro.S)
		}
		rr := rplan.Report()
		c.Check(statusOf(rr, "S", CoveragePointerNotNil).Status == StatusReachedNotMet,
			"depth-truncated field is reached but cannot be non-nil, got %s",
			statusOf(rr, "S", CoveragePointerNotNil).Status)

		// SkipFieldsWithPattern still skips, and the final (zero) value is
		// what gets accounted.
		type skipStruct struct {
			XXX_Skip int
			Keep     int
		}
		sf := NewWithSeed(seed + 4).SkipFieldsWithPattern(regexp.MustCompile(`^XXX_`))
		skipPlan := sf.EnableCoverage([]Obligation{
			{Path: "XXX_Skip", Kind: CoverageIntRange, Min: 5, Max: 15},
			{Path: "Keep", Kind: CoverageIntRange, Min: 5, Max: 15},
		}, 6)
		var so skipStruct
		for i := 0; i < 6; i++ {
			sf.Fuzz(&so)
			c.Check(so.XXX_Skip == 0, "skipped field must stay zero, got %d", so.XXX_Skip)
		}
		skr := skipPlan.Report()
		c.Check(statusOf(skr, "XXX_Skip", CoverageIntRange).Status == StatusReachedNotMet,
			"skipped zero field cannot reach 5..15, got %s",
			statusOf(skr, "XXX_Skip", CoverageIntRange).Status)
		c.Check(statusOf(skr, "Keep", CoverageIntRange).Status == StatusSatisfied,
			"kept field should cover the interval, got %s",
			statusOf(skr, "Keep", CoverageIntRange).Status)

		// A zero budget records rounds but settles nothing.
		zf := NewWithSeed(seed + 5)
		zplan := zf.EnableCoverage(bcPlan(), 0)
		var zo bcOuter
		zf.Fuzz(&zo)
		zr := zplan.Report()
		c.Check(zr.Rounds == 1 && !zr.Satisfied, "zero budget reported %+v", zr)
		for _, res := range zr.Results {
			c.Check(res.Status == StatusNeverReached,
				"zero-budget obligation %s should be never reached, got %s",
				res.Obligation.Path, res.Status)
		}

		// RandSource remains supported and is reported with an unknown seed.
		var rsObj bcOuter
		rsf := New().RandSource(rand.NewSource(seed))
		rsPlan := rsf.EnableCoverage(bcPlan(), 3)
		rsf.Fuzz(&rsObj)
		c.Check(rsPlan.Report().Seed == -1, "RandSource fuzzer should report seed -1")

		// NewFromGoFuzz keeps its byte-source sequence when coverage wraps
		// the Source64: with only an unreachable obligation, every draw is
		// delegated one-to-one, so the produced values must be identical.
		data := []byte("H0000000\x00boundary-coverage-bytes!!")
		byteRef := NewFromGoFuzz(append([]byte(nil), data...))
		byteCov := NewFromGoFuzz(append([]byte(nil), data...))
		bytePlan := byteCov.EnableCoverage([]Obligation{
			{Path: "Absent", Kind: CoveragePointerNil},
		}, 6)
		var refObj, covObj bcOuter
		byteStreamEqual := true
		for i := 0; i < 6; i++ {
			byteRef.Fuzz(&refObj)
			byteCov.Fuzz(&covObj)
			if !reflect.DeepEqual(refObj, covObj) {
				byteStreamEqual = false
			}
		}
		c.Check(byteStreamEqual, "byte source sequence changed under coverage")
		c.Check(bytePlan.Report().Draws > 0, "byte-source draws should be counted")
		c.Check(statusOf(bytePlan.Report(), "Absent", CoveragePointerNil).Status == StatusNeverReached,
			"absent byte-source path must be never reached")

		// Unsigned integers honor the same closed-interval boundaries.
		type uintStruct struct {
			U uint32
		}
		uf := NewWithSeed(seed + 7)
		uplan := uf.EnableCoverage([]Obligation{
			{Path: "U", Kind: CoverageIntRange, Min: 7, Max: 9}, // mid 8
		}, 6)
		seenU := map[uint32]bool{}
		var uo uintStruct
		for i := 0; i < 6; i++ {
			uf.Fuzz(&uo)
			seenU[uo.U] = true
		}
		ur := uplan.Report()
		c.Check(ur.Satisfied, "unsigned boundary plan not satisfied:\n%s", ur)
		for _, want := range []uint32{7, 8, 9} {
			c.Check(seenU[want], "unsigned field never took boundary %d; seen %v", want, seenU)
		}

		// A type mismatch is reported as a note rather than corrupting state.
		type wrongKind struct {
			S string
			P *int
		}
		wf := NewWithSeed(seed + 6)
		wplan := wf.EnableCoverage([]Obligation{
			{Path: "S", Kind: CoverageIntRange, Min: 1, Max: 2},
			{Path: "P", Kind: CoverageCollectionEmpty},
		}, 4)
		var wo wrongKind
		for i := 0; i < 4; i++ {
			wf.Fuzz(&wo)
		}
		wr := wplan.Report()
		sRes := statusOf(wr, "S", CoverageIntRange)
		c.Check(sRes.Status == StatusReachedNotMet && sRes.Note != "",
			"string field with int obligation should note mismatch, got %s note=%q",
			sRes.Status, sRes.Note)
		pRes := statusOf(wr, "P", CoverageCollectionEmpty)
		c.Check(pRes.Status == StatusReachedNotMet && pRes.Note != "",
			"pointer field with collection obligation should note mismatch, got %s note=%q",
			pRes.Status, pRes.Note)

		// Pointer obligations are evaluated against the pointer itself, not
		// the dereferenced value, so a satisfied result carries no mismatch
		// note even when the pointee is an integer.
		type ptrInt struct {
			P *int
		}
		pf := NewWithSeed(seed + 8).NilChance(0.5)
		pplan := pf.EnableCoverage([]Obligation{
			{Path: "P", Kind: CoveragePointerNil},
			{Path: "P", Kind: CoveragePointerNotNil},
		}, 8)
		var po ptrInt
		for i := 0; i < 8; i++ {
			pf.Fuzz(&po)
		}
		pr := pplan.Report()
		for _, kind := range []CoverageKind{CoveragePointerNil, CoveragePointerNotNil} {
			res := statusOf(pr, "P", kind)
			c.Check(res.Status == StatusSatisfied && res.Note == "",
				"pointer obligation %s should be satisfied with no note, got %s note=%q",
				kind, res.Status, res.Note)
		}

		// Invalid plans are rejected up front.
		func() {
			defer func() {
				c.Check(recover() != nil, "Min > Max plan should panic")
			}()
			NewWithSeed(seed).EnableCoverage([]Obligation{
				{Path: "A.B", Kind: CoverageIntRange, Min: 9, Max: 1},
			}, 1)
		}()
		func() {
			defer func() {
				c.Check(recover() != nil, "invalid path segment should panic")
			}()
			NewWithSeed(seed).EnableCoverage([]Obligation{
				{Path: "A.0bad", Kind: CoveragePointerNil},
			}, 1)
		}()
	})
}

func sortedInts(m map[int]bool) []int {
	out := make([]int, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Ints(out)
	return out
}

func sortedStrings(m map[string]bool) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}
