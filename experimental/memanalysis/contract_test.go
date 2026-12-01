package memanalysis

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"testing"

	"github.com/tetratelabs/wazero/internal/wasm"
	"github.com/tetratelabs/wazero/task_support/taskcheck"
)

// loadCrosscallSample reads the shared controlled sample and its manifest.
func loadCrosscallSample(t *testing.T) ([]byte, Plan) {
	t.Helper()
	root := filepath.Join("..", "..")
	binaryWasm, err := os.ReadFile(filepath.Join(root, "samples", "crosscall.wasm"))
	if err != nil {
		t.Fatalf("read crosscall.wasm: %v", err)
	}
	planJSON, err := os.ReadFile(filepath.Join(root, "samples", "crosscall.json"))
	if err != nil {
		t.Fatalf("read crosscall.json: %v", err)
	}
	var plan Plan
	if err = json.Unmarshal(planJSON, &plan); err != nil {
		t.Fatalf("decode crosscall plan: %v", err)
	}
	return binaryWasm, plan
}

// findEvent returns the first event with the given function and Body offset.
func findEvent(t *testing.T, report Report, function, offset uint32) WriteEvent {
	t.Helper()
	for _, e := range report.Writes {
		if e.Function == function && e.Offset == offset {
			return e
		}
	}
	t.Fatalf("no write event for function %d offset %d", function, offset)
	return WriteEvent{}
}

// TestObjectBoundary covers whole-interval neighbour landing, partial overflow
// and the legal counter-case, including first-invalid addresses and victims.
func TestObjectBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Objects: a=[16,8), b=[24,8), adjacent neighbours in one page.
		objects := []Object{
			{ID: "a", Base: 16, Size: 8},
			{ID: "b", Base: 24, Size: 8},
		}

		// f0: a legal write, a whole-interval neighbour write, a partial overflow.
		f0 := &funcBuilder{}
		f0.store32Value("a", 0x11111111, 16) // 16..20, fully inside a
		f0.store32Value("a", 0x22222222, 24) // 24..28, entirely inside b although bound to a
		f0.store32Value("a", 0x33333333, 20) // 20..24, fully inside a (end boundary)
		f0.store32Value("a", 0x44444444, 22) // 22..26, straddles a and b
		binaryWasm, targets := buildModule(moduleSpec{
			funcs:   []*funcBuilder{f0},
			exports: []string{"run"},
			min:     1, max: 1,
		})
		plan := Plan{
			Objects: objects,
			Targets: targets,
			Calls:   []Call{{Export: "run"}},
		}

		report, err := Analyze(context.Background(), binaryWasm, plan)
		c.Check(err == nil, "Analyze accepted the boundary module: %v", err)
		c.Check(len(report.Writes) == 4, "all four stores produced events, got %d", len(report.Writes))

		legal := findEvent(t, report, 0, f0.writes[0].offset)
		c.Check(legal.Kind == "legal" && legal.Committed, "first in-bounds store is legal and committed")
		c.Check(legal.FirstInvalid == nil && legal.Side == "", "legal event carries no invalid boundary fields")
		c.Check(len(legal.Victims) == 0, "legal store has no victims: %v", legal.Victims)

		neighbour := findEvent(t, report, 0, f0.writes[1].offset)
		c.Check(neighbour.Kind == "object-overflow", "whole interval landing in neighbour is object-overflow, got %q", neighbour.Kind)
		c.Check(neighbour.Committed, "overflow write is still committed so later corruption is observable")
		c.Check(neighbour.Dst == 24 && neighbour.FirstInvalid != nil && *neighbour.FirstInvalid == 24,
			"start already outside the bound object is itself first_invalid")
		c.Check(neighbour.Side == "destination", "overflow side is destination: %q", neighbour.Side)
		c.Check(len(neighbour.Victims) == 1 && neighbour.Victims[0] == "b", "neighbour object b is the victim: %v", neighbour.Victims)

		endBoundary := findEvent(t, report, 0, f0.writes[2].offset)
		c.Check(endBoundary.Kind == "legal", "write ending exactly at the object end is legal: %q", endBoundary.Kind)

		partial := findEvent(t, report, 0, f0.writes[3].offset)
		c.Check(partial.Kind == "object-overflow" && partial.FirstInvalid != nil && *partial.FirstInvalid == 24,
			"partial overflow reports the object end as first_invalid")
		c.Check(len(partial.Victims) == 1 && partial.Victims[0] == "b", "partial overflow victim is b: %v", partial.Victims)

		// Counter-case: rebinding the neighbour write to b makes the same executed
		// store legal, proving the manifest binding drives the classification.
		rebound := make([]Target, len(targets))
		copy(rebound, targets)
		for i := range rebound {
			if rebound[i].Offset == f0.writes[1].offset {
				rebound[i].Object = "b"
			}
		}
		report2, err := Analyze(context.Background(), binaryWasm, Plan{
			Objects: objects, Targets: rebound, Calls: []Call{{Export: "run"}},
		})
		c.Check(err == nil, "rebound plan is accepted: %v", err)
		reboundEvent := findEvent(t, report2, 0, f0.writes[1].offset)
		c.Check(reboundEvent.Kind == "legal", "the same bytes are legal when bound to the object they land in")
	})
}

// TestWriteOrigins covers sourced legal writes, narrow provenance clearing and
// per-byte provenance across an overlapping memory.copy.
func TestWriteOrigins(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		objects := []Object{{ID: "o", Base: 16, Size: 8}}
		sources := []Source{
			{ID: "seed", Offset: 0, Bytes: []byte{0x2a}},
			{ID: "mark-b", Offset: 10, Bytes: []byte{0x0b, 0x0c}},
		}

		// f0: sourced 4-byte store, then a constant narrow overwrite of its first byte.
		f0 := &funcBuilder{}
		f0.store32FromLoad("o", 16, 0) // value derived from the "seed" input byte
		f0.store8Value("o", 7, 16)     // clean constant: must clear the old input source on byte 16
		// Observe byte 16 (cleared) and byte 17 (still tagged) through narrow loads.
		f0.store8FromLoad("o", 20, 16)
		f0.store8FromLoad("o", 21, 17)

		// f1: overlapping copy [9,13) -> [8,12). Initial tags: 0=seed, 10..11=mark-b.
		// After the memmove, destination bytes must keep per-byte source snapshots:
		// 8<-9 (none), 9<-10 (mark-b), 10<-11 (mark-b), 11<-12 (none).
		f1 := &funcBuilder{}
		f1.i32Const(8) // dst
		f1.i32Const(9) // src
		f1.i32Const(4) // n
		f1.memoryCopy("o")
		for _, addr := range []int32{8, 9, 10, 11} {
			f1.store8FromLoad("o", 16+(addr-8), addr)
		}

		binaryWasm, targets := buildModule(moduleSpec{
			funcs: []*funcBuilder{f0, f1}, exports: []string{"origin", "overlap"},
			min: 1, max: 1,
		})
		plan := Plan{
			Objects: objects, Sources: sources, Targets: targets,
			Calls: []Call{{Export: "origin"}, {Export: "overlap"}},
		}
		report, err := Analyze(context.Background(), binaryWasm, plan)
		c.Check(err == nil, "Analyze accepted the origin module: %v", err)

		fullStore := findEvent(t, report, 0, f0.writes[0].offset)
		c.Check(fullStore.Kind == "legal", "sourced store is legal")
		c.Check(len(fullStore.Data.Sources) == 1 && fullStore.Data.Sources[0] == "seed",
			"store data carries the input source: %v", fullStore.Data.Sources)
		c.Check(len(fullStore.Address.Sources) == 0, "constant address has no source: %v", fullStore.Address.Sources)
		c.Check(len(fullStore.LengthOrigin.Sources) == 0 && len(fullStore.LengthOrigin.Writes) == 0,
			"fixed store width has no length origin: %+v", fullStore.LengthOrigin)

		narrow := findEvent(t, report, 0, f0.writes[1].offset)
		c.Check(narrow.Length == 1, "narrow store width is one byte: %d", narrow.Length)
		c.Check(len(narrow.Data.Sources) == 0 && len(narrow.Data.Writes) == 0,
			"clean constant value has no provenance: %+v", narrow.Data)

		cleared := findEvent(t, report, 0, f0.writes[2].offset)
		c.Check(len(cleared.Data.Sources) == 0,
			"narrow overwrite cleared the input source on the covered byte: %v", cleared.Data.Sources)
		c.Check(len(cleared.Data.Writes) == 1 && cleared.Data.Writes[0] == narrow.ID,
			"the covering narrow write id is retained instead: %v", cleared.Data.Writes)
		surviving := findEvent(t, report, 0, f0.writes[3].offset)
		c.Check(len(surviving.Data.Sources) == 1 && surviving.Data.Sources[0] == "seed",
			"uncovered neighbour byte keeps the old input source: %v", surviving.Data.Sources)
		c.Check(len(surviving.Data.Writes) == 1 && surviving.Data.Writes[0] == fullStore.ID,
			"uncovered neighbour byte keeps the original write id: %v", surviving.Data.Writes)

		// The overlapping copy must preserve per-byte differences rather than
		// stamping the union of the whole source interval onto every destination.
		observed := map[uint64][]string{}
		for _, ref := range f1.writes[1:] { // the four observing store8 events
			ev := findEvent(t, report, 1, ref.offset)
			observed[ev.Dst] = ev.Data.Sources
		}
		c.Check(len(observed[16]) == 0, "byte 8 snapshot had no source: %v", observed[16])
		c.Check(len(observed[17]) == 1 && observed[17][0] == "mark-b", "byte 9 inherited mark-b: %v", observed[17])
		c.Check(len(observed[18]) == 1 && observed[18][0] == "mark-b", "byte 10 inherited mark-b: %v", observed[18])
		c.Check(len(observed[19]) == 0, "byte 11 snapshot had no source: %v", observed[19])

		// Counter-case: removing the "seed" source must leave the sourced store
		// without input provenance while the module still executes.
		noSource := Plan{
			Objects: objects, Targets: targets,
			Calls: []Call{{Export: "origin"}},
		}
		report3, err := Analyze(context.Background(), binaryWasm, noSource)
		c.Check(err == nil, "plan without sources is accepted: %v", err)
		fullStore3 := findEvent(t, report3, 0, f0.writes[0].offset)
		c.Check(len(fullStore3.Data.Sources) == 0, "unseeded memory has no input source: %v", fullStore3.Data.Sources)

		// select keeps only the selected value's provenance: with condition zero
		// the second operand (sourced) wins, with condition one the clean first wins.
		// The store pops value then address, so the destination is pushed first.
		selSources := []Source{{ID: "pick", Offset: 0, Bytes: []byte{1}}}
		selTrue := &funcBuilder{}
		selTrue.i32Const(16)  // destination address
		selTrue.i32Const(100) // v1, clean
		selTrue.load8U(0)     // v2, tagged "pick"
		selTrue.i32Const(1)   // condition: select v1
		selTrue.emit(wasm.OpcodeSelect)
		selTrue.store8Opcode("o")
		selFalse := &funcBuilder{}
		selFalse.i32Const(17)  // destination address
		selFalse.i32Const(100) // v1, clean
		selFalse.load8U(0)     // v2, tagged "pick"
		selFalse.i32Const(0)   // condition: select v2
		selFalse.emit(wasm.OpcodeSelect)
		selFalse.store8Opcode("o")
		selBinary, selTargets := buildModule(moduleSpec{
			funcs: []*funcBuilder{selTrue, selFalse}, exports: []string{"sel1", "sel0"},
			min: 1, max: 1,
		})
		selReport, err := Analyze(context.Background(), selBinary, Plan{
			Objects: objects, Sources: selSources, Targets: selTargets,
			Calls: []Call{{Export: "sel1"}, {Export: "sel0"}},
		})
		c.Check(err == nil, "select module analyzed: %v", err)
		sel1Event := findEvent(t, selReport, 0, selTrue.writes[0].offset)
		c.Check(len(sel1Event.Data.Sources) == 0, "select with condition one keeps the clean operand: %v", sel1Event.Data.Sources)
		sel0Event := findEvent(t, selReport, 1, selFalse.writes[0].offset)
		c.Check(len(sel0Event.Data.Sources) == 1 && sel0Event.Data.Sources[0] == "pick",
			"select with condition zero keeps the sourced operand: %v", sel0Event.Data.Sources)

		// memory.fill propagates value and length provenance; a zero-length copy is
		// legal, touches no object and carries no data provenance.
		fillFn := &funcBuilder{}
		fillFn.i32Const(16) // dst
		fillFn.load8U(0)    // fill value derived from "seed"
		fillFn.i32Const(3)  // constant length
		fillFn.memoryFill("o")
		zeroCopy := &funcBuilder{}
		zeroCopy.i32Const(16) // dst
		zeroCopy.i32Const(24) // src
		zeroCopy.i32Const(0)  // n = 0
		zeroCopy.memoryCopy("o")
		fillBinary, fillTargets := buildModule(moduleSpec{
			funcs: []*funcBuilder{fillFn, zeroCopy}, exports: []string{"fill", "zerocopy"},
			min: 1, max: 1,
		})
		fillReport, err := Analyze(context.Background(), fillBinary, Plan{
			Objects: []Object{{ID: "o", Base: 16, Size: 16}},
			Sources: []Source{{ID: "seed", Offset: 0, Bytes: []byte{0x2a}}},
			Targets: fillTargets,
			Calls:   []Call{{Export: "fill"}, {Export: "zerocopy"}},
		})
		c.Check(err == nil, "fill module analyzed: %v", err)
		fillEvent := findEvent(t, fillReport, 0, fillFn.writes[0].offset)
		c.Check(fillEvent.Kind == "legal" && fillEvent.Length == 3, "fill is legal with the runtime length")
		c.Check(len(fillEvent.Data.Sources) == 1 && fillEvent.Data.Sources[0] == "seed",
			"fill data follows the value operand: %v", fillEvent.Data.Sources)
		c.Check(len(fillEvent.LengthOrigin.Sources) == 0, "constant fill length has no origin")
		zeroEvent := findEvent(t, fillReport, 1, zeroCopy.writes[0].offset)
		c.Check(zeroEvent.Kind == "legal" && zeroEvent.Length == 0, "zero-length copy is legal")
		c.Check(len(zeroEvent.Victims) == 0, "zero-length copy has no victims: %v", zeroEvent.Victims)
		c.Check(len(zeroEvent.Data.Sources) == 0 && len(zeroEvent.Data.Writes) == 0,
			"zero-length copy carries no data provenance: %+v", zeroEvent.Data)
	})
}

// TestCrossCallEvidence covers data-derived address/length, trap persistence with
// re-entry, and cross-call write references on the public crosscall sample.
func TestCrossCallEvidence(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Independent module: addresses and lengths are loaded from input bytes.
		objects := []Object{{ID: "o", Base: 16, Size: 16}}
		sources := []Source{
			{ID: "ptr", Offset: 0, Bytes: []byte{20, 0, 0, 0}}, // i32le 20
			{ID: "len", Offset: 4, Bytes: []byte{3, 0, 0, 0}},  // i32le 3
		}
		f0 := &funcBuilder{}
		f0.load32(0) // dst derived from "ptr"
		f0.i32Const(8)
		f0.load32(4) // n derived from "len"
		f0.memoryCopy("o")
		binaryWasm, targets := buildModule(moduleSpec{
			funcs: []*funcBuilder{f0}, exports: []string{"derive"},
			min: 1, max: 1,
		})
		report, err := Analyze(context.Background(), binaryWasm, Plan{
			Objects: objects, Sources: sources, Targets: targets,
			Calls: []Call{{Export: "derive"}},
		})
		c.Check(err == nil, "data-derived module analyzed: %v", err)
		derived := findEvent(t, report, 0, f0.writes[0].offset)
		c.Check(derived.Dst == 20 && derived.Length == 3, "runtime address and length reached the event: dst=%d n=%d", derived.Dst, derived.Length)
		c.Check(len(derived.Address.Sources) == 1 && derived.Address.Sources[0] == "ptr",
			"address provenance comes from ptr: %v", derived.Address.Sources)
		c.Check(len(derived.LengthOrigin.Sources) == 1 && derived.LengthOrigin.Sources[0] == "len",
			"length provenance comes from len: %v", derived.LengthOrigin.Sources)
		c.Check(derived.SourceAddress != nil && len(derived.SourceAddress.Sources) == 0,
			"constant source address has no provenance")

		// Trap persistence: a committed byte survives a later linear-oob in the same
		// call, and a subsequent call observes it through a fresh invocation.
		f1 := &funcBuilder{}
		f1.store8Value("o", 99, 16)       // committed first
		f1.store16Wide("o", 1, 1, 0xffff) // static offset pushes the wide address past the memory limit
		f2 := &funcBuilder{}
		f2.store8FromLoad("o", 24, 16) // re-entrant observation of the byte written before the trap
		binaryTrap, targetsTrap := buildModule(moduleSpec{
			funcs: []*funcBuilder{f1, f2}, exports: []string{"boomer", "observe"},
			min: 1, max: 1,
		})
		trapReport, err := Analyze(context.Background(), binaryTrap, Plan{
			Objects: objects, Targets: targetsTrap,
			Calls: []Call{{Export: "boomer"}, {Export: "observe"}},
		})
		c.Check(err == nil, "trap is contained inside the report, not an Analyze error: %v", err)
		c.Check(len(trapReport.Calls) == 2 && trapReport.Calls[0].Status == "trap" && trapReport.Calls[1].Status == "ok",
			"the trapped call is recorded and the next call re-enters: %+v", trapReport.Calls)
		c.Check(len(trapReport.Calls[0].Results) == 0, "trapped call reports no results")
		oobEvent := findEvent(t, trapReport, 0, f1.writes[1].offset)
		c.Check(oobEvent.Kind == "linear-oob" && !oobEvent.Committed, "oob store is linear-oob and not committed")
		c.Check(oobEvent.Dst == uint64(0x10000), "wide dst keeps the full uint64 sum without 32-bit truncation: %d", oobEvent.Dst)
		c.Check(oobEvent.FirstInvalid != nil && *oobEvent.FirstInvalid == 65536, "first invalid is the memory limit")
		observeEvent := findEvent(t, trapReport, 1, f2.writes[0].offset)
		c.Check(len(observeEvent.Data.Writes) == 1 && observeEvent.Data.Writes[0] == 1,
			"re-entrant read traces back to the pre-trap write event 1: %+v", observeEvent.Data)

		// Public sample: continuous event ids and cross-call write references.
		sampleBinary, samplePlan := loadCrosscallSample(t)
		sampleReport, err := Analyze(context.Background(), sampleBinary, samplePlan)
		c.Check(err == nil, "crosscall sample analyzed: %v", err)
		c.Check(len(sampleReport.Calls) == 8, "all eight planned calls ran: %d", len(sampleReport.Calls))
		var trapped, okAfterTrap int
		for _, cr := range sampleReport.Calls {
			if cr.Status == "trap" {
				trapped++
			}
			if cr.Call > 6 && cr.Status == "ok" {
				okAfterTrap++
			}
		}
		c.Check(trapped == 1 && okAfterTrap == 2, "one trap then two successful re-entries")
		c.Check(sampleReport.Writes[0].ID == 1 && sampleReport.Writes[len(sampleReport.Writes)-1].ID == uint64(len(sampleReport.Writes)),
			"event ids are continuous from 1 and never reset")
		helperCall2 := sampleReport.Writes[2]
		c.Check(len(helperCall2.Address.Writes) == 1 && helperCall2.Address.Writes[0] == 1,
			"helper address remembers the previous call's write: %v", helperCall2.Address.Writes)
		c.Check(helperCall2.Kind == "object-overflow" && len(helperCall2.Victims) == 1 && helperCall2.Victims[0] == "state",
			"the overflowing helper write names the state victim: %+v", helperCall2)
		last := sampleReport.Writes[len(sampleReport.Writes)-1]
		c.Check(len(last.Address.Writes) > 0, "the final copy still references earlier cross-call writes: %v", last.Address.Writes)
	})
}

// TestAnalysisLifecycle covers manifest rejection, dead-code instruction
// rejection, context cancellation, input immutability and report independence.
func TestAnalysisLifecycle(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		objects := []Object{{ID: "o", Base: 16, Size: 8}}
		f0 := &funcBuilder{}
		f0.store8Value("o", 1, 16)
		binaryWasm, targets := buildModule(moduleSpec{
			funcs: []*funcBuilder{f0}, exports: []string{"run"}, min: 1, max: 1,
		})
		goodPlan := Plan{Objects: objects, Targets: targets, Calls: []Call{{Export: "run"}}}

		// Happy path baseline.
		report, err := Analyze(context.Background(), binaryWasm, goodPlan)
		c.Check(err == nil, "valid plan runs: %v", err)
		c.Check(len(report.Writes) == 1 && report.Writes[0].Kind == "legal", "one legal event recorded")

		// Inputs must not be mutated.
		binaryCopy := append([]byte(nil), binaryWasm...)
		planCopy := jsonRoundTripPlan(t, goodPlan)
		_, err = Analyze(context.Background(), binaryWasm, goodPlan)
		c.Check(err == nil, "re-run succeeds")
		c.Check(string(binaryWasm) == string(binaryCopy), "binary bytes are untouched")
		c.Check(jsonEqual(goodPlan, planCopy), "plan content is untouched")

		// Two independent Analyze runs do not share event state.
		reportA, errA := Analyze(context.Background(), binaryWasm, goodPlan)
		reportB, errB := Analyze(context.Background(), binaryWasm, goodPlan)
		c.Check(errA == nil && errB == nil, "independent runs both succeed")
		c.Check(reportA.Writes[0].ID == reportB.Writes[0].ID && reportA.Writes[0].ID == 1,
			"each run restarts event ids at 1")

		// The returned report remains usable after the internal runtime closes.
		marshaled, err := json.Marshal(report)
		c.Check(err == nil, "report marshals independently of the closed runtime")
		c.Check(string(marshaled) != "" && jsonContainsEmptyArrays(marshaled), "empty sets marshal as []")

		// Invalid manifests are rejected before any function executes.
		invalidPlans := map[string]Plan{
			"duplicate object id": {
				Objects: []Object{{ID: "o", Base: 16, Size: 8}, {ID: "o", Base: 32, Size: 8}},
				Targets: targets, Calls: []Call{{Export: "run"}},
			},
			"overlapping objects": {
				Objects: []Object{{ID: "o", Base: 16, Size: 8}, {ID: "p", Base: 20, Size: 8}},
				Targets: targets, Calls: []Call{{Export: "run"}},
			},
			"empty object": {
				Objects: []Object{{ID: "o", Base: 16, Size: 0}},
				Targets: targets, Calls: []Call{{Export: "run"}},
			},
			"object outside initial memory": {
				Objects: []Object{{ID: "o", Base: 65535, Size: 2}},
				Targets: targets, Calls: []Call{{Export: "run"}},
			},
			"duplicate source id": {
				Objects: objects, Targets: targets,
				Sources: []Source{{ID: "s", Offset: 0, Bytes: []byte{1}}, {ID: "s", Offset: 2, Bytes: []byte{2}}},
				Calls:   []Call{{Export: "run"}},
			},
			"missing target": {
				Objects: objects, Targets: targets[:0], Calls: []Call{{Export: "run"}},
			},
			"unknown target object": {
				Objects: objects,
				Targets: []Target{{Function: targets[0].Function, Offset: targets[0].Offset, Object: "ghost"}},
				Calls:   []Call{{Export: "run"}},
			},
			"target on immediate byte": {
				Objects: objects,
				Targets: []Target{{Function: 0, Offset: targets[0].Offset + 1, Object: "o"}},
				Calls:   []Call{{Export: "run"}},
			},
			"unknown export": {
				Objects: objects, Targets: targets, Calls: []Call{{Export: "ghost"}},
			},
			"wrong arg count": {
				Objects: objects, Targets: targets, Calls: []Call{{Export: "run", Args: []uint32{1}}},
			},
		}
		for name, bad := range invalidPlans {
			_, err := Analyze(context.Background(), binaryWasm, bad)
			c.Check(err != nil, "invalid plan rejected: %s", name)
		}

		// A target aimed at a read instruction is rejected rather than treated as a write.
		loadBuilder := &funcBuilder{}
		loadBuilder.load8U(16)
		loadBuilder.store8Value("o", 1, 16)
		loadBinary, loadTargets := buildModule(moduleSpec{
			funcs: []*funcBuilder{loadBuilder}, exports: []string{"run"}, min: 1, max: 1,
		})
		readTarget := []Target{{Function: 0, Offset: 0, Object: "o"}} // offset 0 is i32.const, not a write
		_, err = Analyze(context.Background(), loadBinary, Plan{
			Objects: objects, Targets: readTarget, Calls: []Call{{Export: "run"}},
		})
		c.Check(err != nil, "non-write offset rejected: %v", err)
		_ = loadTargets

		// Duplicate target entries are rejected.
		dupTargets := append([]Target(nil), targets...)
		dupTargets = append(dupTargets, targets[0])
		_, err = Analyze(context.Background(), binaryWasm, Plan{
			Objects: objects, Targets: dupTargets, Calls: []Call{{Export: "run"}},
		})
		c.Check(err != nil, "duplicate target rejected")

		// Unsupported instruction inside dead code is rejected up front.
		deadBinary := deadCodeModule(t)
		_, err = Analyze(context.Background(), deadBinary, Plan{
			Objects: objects, Targets: []Target{}, Calls: []Call{{Export: "run"}},
		})
		c.Check(err != nil, "unsupported dead-code instruction rejected: %v", err)

		// The same shape with only supported dead-code instructions is accepted and
		// traps at unreachable when called.
		supportedDeadBinary := supportedDeadCodeModule(t)
		deadReport, err := Analyze(context.Background(), supportedDeadBinary, Plan{
			Objects: objects, Targets: []Target{}, Calls: []Call{{Export: "run"}},
		})
		c.Check(err == nil, "supported dead code is accepted: %v", err)
		c.Check(len(deadReport.Calls) == 1 && deadReport.Calls[0].Status == "trap", "unreachable traps at runtime")

		// Context cancellation interrupts an infinite loop and returns an error.
		loopBinary := infiniteLoopModule(t)
		ctx, cancel := context.WithCancel(context.Background())
		cancel()
		_, err = Analyze(ctx, loopBinary, Plan{
			Objects: objects, Targets: []Target{}, Calls: []Call{{Export: "run"}},
		})
		c.Check(err != nil, "canceled context interrupts analysis: %v", err)
	})
}

// deadCodeModule places an unsupported i64.const after an unreachable so the
// instruction is never executed but must still be rejected.
func deadCodeModule(t *testing.T) []byte {
	t.Helper()
	fn := &funcBuilder{}
	fn.emit(wasm.OpcodeUnreachable)
	fn.emit(wasm.OpcodeI64Const, 0) // 0x42, outside the i32-only supported set
	// buildModule appends the terminating end.
	binaryWasm, _ := buildModule(moduleSpec{
		funcs: []*funcBuilder{fn}, exports: []string{"run"}, min: 1, max: 1,
	})
	return binaryWasm
}

// supportedDeadCodeModule is the accepted counterpart: all opcodes are in the
// supported subset and execution still traps at the terminal unreachable.
func supportedDeadCodeModule(t *testing.T) []byte {
	t.Helper()
	fn := &funcBuilder{}
	fn.emit(wasm.OpcodeNop)
	fn.emit(wasm.OpcodeUnreachable)
	binaryWasm, _ := buildModule(moduleSpec{
		funcs: []*funcBuilder{fn}, exports: []string{"run"}, min: 1, max: 1,
	})
	return binaryWasm
}

// infiniteLoopModule encodes (loop (br 0)) with no write instructions.
func infiniteLoopModule(t *testing.T) []byte {
	t.Helper()
	fn := &funcBuilder{}
	fn.emit(wasm.OpcodeLoop, 0x40)
	fn.emit(wasm.OpcodeBr, 0x00)
	fn.emit(wasm.OpcodeEnd) // closes the loop; buildModule adds the function end
	binaryWasm, _ := buildModule(moduleSpec{
		funcs: []*funcBuilder{fn}, exports: []string{"run"}, min: 1, max: 1,
	})
	return binaryWasm
}

func jsonRoundTripPlan(t *testing.T, p Plan) Plan {
	t.Helper()
	raw, err := json.Marshal(p)
	if err != nil {
		t.Fatal(err)
	}
	var out Plan
	if err = json.Unmarshal(raw, &out); err != nil {
		t.Fatal(err)
	}
	return out
}

func jsonEqual(a, b Plan) bool {
	ra, _ := json.Marshal(a)
	rb, _ := json.Marshal(b)
	return string(ra) == string(rb)
}

// jsonContainsEmptyArrays verifies the report renders empty collections as [].
func jsonContainsEmptyArrays(raw []byte) bool {
	var probe map[string]json.RawMessage
	if err := json.Unmarshal(raw, &probe); err != nil {
		return false
	}
	for _, key := range []string{"calls", "writes", "objects"} {
		if string(probe[key]) == "null" {
			return false
		}
	}
	return true
}
