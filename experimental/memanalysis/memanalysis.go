// Package memanalysis performs dynamic memory-corruption analysis of controlled
// Wasm samples. It is an experimental, manifest-driven boundary checker: the
// sample author supplies trusted side-channel information (object intervals,
// input sources, per-write intended targets and an invocation plan), and
// Analyze reports where each executed write actually lands relative to the
// declared objects and where its address, length and data came from.
//
// This is dynamic boundary analysis under an explicit manifest, not a proof of
// safety for arbitrary Wasm. Wasm itself has no object boundaries; the objects
// here exist only because the plan declares them. A clean report means the
// executed writes stayed within the declared intervals for this particular
// input and call sequence; it says nothing about unlisted inputs, unexecuted
// paths or modules outside the supported instruction subset.
//
// Analysis runs on wazero's interpreter compilation and execution path. The
// interpreter's lowered operations drive a parallel provenance VM; no second
// Wasm interpreter is implemented, and conclusions are not derived by diffing
// memory before and after execution.
package memanalysis

import (
	"context"
	"fmt"

	"github.com/tetratelabs/wazero/api"
	"github.com/tetratelabs/wazero/internal/engine/interpreter"
	"github.com/tetratelabs/wazero/internal/wasm"
	"github.com/tetratelabs/wazero/internal/wasm/binary"
)

// Object declares one static, non-empty, non-overlapping half-open interval
// [Base, Base+Size) in the module's initial linear memory. Objects are trusted
// manifest data; they are never inferred from the Wasm binary.
type Object struct {
	ID   string `json:"id"`
	Base uint32 `json:"base"`
	Size uint32 `json:"size"`
}

// Source declares input bytes written into linear memory after instantiation
// but before the first call. Bytes outside source intervals have no source.
type Source struct {
	ID     string `json:"id"`
	Offset uint32 `json:"offset"`
	Bytes  []byte `json:"bytes"`
}

// Target binds one write instruction to the object it was intended to write.
// Function is the local function index and Offset is the byte offset of the
// instruction's first opcode byte inside that function's Body (offset zero is
// the first instruction, excluding the local declaration vector).
type Target struct {
	Function uint32 `json:"function"`
	Offset   uint32 `json:"offset"`
	Object   string `json:"object"`
}

// Call is one exported function invocation, in plan order.
type Call struct {
	Export string   `json:"export"`
	Args   []uint32 `json:"args"`
}

// Plan is the sample author's manifest and invocation sequence.
type Plan struct {
	Objects []Object `json:"objects"`
	Sources []Source `json:"sources"`
	Targets []Target `json:"targets"`
	Calls   []Call   `json:"calls"`
}

// Origin is a de-duplicated, ordered provenance set. Sources lists input
// source IDs and Writes lists earlier successful write event ids.
type Origin struct {
	Sources []string `json:"sources"`
	Writes  []uint64 `json:"writes"`
}

// WriteEvent describes one write instruction that was actually reached,
// including legal, zero-length and finally-trapping attempts.
type WriteEvent struct {
	// ID is continuous from 1 across the whole call sequence and never resets.
	ID uint64 `json:"id"`
	// Call is the 1-based position of the call in which the write executed.
	Call uint32 `json:"call"`
	// Function and Offset locate the instruction in its original function Body.
	Function uint32 `json:"function"`
	Offset   uint32 `json:"offset"`
	// Opcode is the instruction opcode; 0xfc-prefixed instructions are encoded
	// as 0xfc00|sub-opcode (memory.copy = 0xfc0a, memory.fill = 0xfc0b).
	Opcode uint32 `json:"opcode"`
	// Target is the object the manifest binds this instruction to.
	Target string `json:"target"`
	// Dst is the wide (non-truncated) destination address. For stores this is
	// the unsigned i32 address operand plus the static memarg offset.
	Dst uint64 `json:"dst"`
	// Length is the actual written width for stores, or the unsigned runtime
	// operand for memory.copy and memory.fill.
	Length uint32 `json:"length"`
	// Src is present only for memory.copy and is its unsigned source address.
	Src *uint64 `json:"src,omitempty"`

	// Kind is legal, object-overflow or linear-oob.
	Kind string `json:"kind"`
	// Committed is false only when the linear-memory boundary rejects the write.
	Committed bool `json:"committed"`
	// FirstInvalid and Side are absent for legal writes. FirstInvalid is the
	// lowest address of the offending interval past its allowed boundary.
	FirstInvalid *uint64 `json:"first_invalid,omitempty"`
	Side         string  `json:"side,omitempty"`
	// Victims are the other declared objects overlapped by a committed write,
	// sorted by ID.
	Victims []string `json:"victims"`

	// Address, LengthOrigin and Data are the provenance sets of the address
	// operand, length operand and written value respectively. Static memarg
	// offsets and fixed store widths carry no provenance.
	Address       Origin  `json:"address"`
	LengthOrigin  Origin  `json:"length_origin"`
	Data          Origin  `json:"data"`
	SourceAddress *Origin `json:"source_address,omitempty"`
}

// CallReport records the outcome of one planned exported call.
type CallReport struct {
	Call    uint32   `json:"call"`
	Export  string   `json:"export"`
	Status  string   `json:"status"`
	Results []uint32 `json:"results"`
	Trap    string   `json:"trap,omitempty"`
}

// ObjectSnapshot is the final byte content of one declared object.
type ObjectSnapshot struct {
	ID    string `json:"id"`
	Bytes []byte `json:"bytes"`
}

// Report is the JSON-marshalable result of Analyze.
type Report struct {
	Calls   []CallReport     `json:"calls"`
	Writes  []WriteEvent     `json:"writes"`
	Objects []ObjectSnapshot `json:"objects"`
}

// Analyze decodes and validates the module and plan under the manifest
// restrictions, creates a private interpreter runtime and one module instance,
// applies the input sources, executes the planned calls in order on the same
// instance, then closes the runtime. A trap in one call is recorded and the
// remaining calls still run.
//
// All manifest and range checks happen before the first function executes;
// invalid input returns an error and never a partial report. The binary, plan
// and their slices are not modified.
func Analyze(ctx context.Context, binaryWasm []byte, plan Plan) (Report, error) {
	if err := ctx.Err(); err != nil {
		return Report{}, err
	}

	module, err := binary.DecodeModule(binaryWasm, api.CoreFeaturesV2,
		wasm.MemoryLimitPages, false, false, false)
	if err != nil {
		return Report{}, fmt.Errorf("memanalysis: decode module: %w", err)
	}
	if err = module.Validate(api.CoreFeaturesV2); err != nil {
		return Report{}, fmt.Errorf("memanalysis: validate module: %w", err)
	}

	writeSites, initialMemoryBytes, err := validateModule(module)
	if err != nil {
		return Report{}, err
	}
	internalPlan, err := validatePlan(plan, module, writeSites, initialMemoryBytes)
	if err != nil {
		return Report{}, err
	}

	data, err := interpreter.RunAnalysis(ctx, binaryWasm, module, internalPlan)
	if err != nil {
		return Report{}, err
	}
	return buildReport(data), nil
}

// buildReport converts the interpreter-level result into the public report.
func buildReport(data *interpreter.AnalysisReportData) Report {
	report := Report{
		Calls:   make([]CallReport, 0, len(data.Calls)),
		Writes:  make([]WriteEvent, 0, len(data.Writes)),
		Objects: make([]ObjectSnapshot, 0, len(data.Objects)),
	}
	for _, c := range data.Calls {
		entry := CallReport{
			Call:   c.Call,
			Export: c.Export,
			Status: c.Status,
			// Empty result sets must marshal as [], never null.
			Results: copyOrEmptyU32(c.Results),
			Trap:    c.Trap,
		}
		report.Calls = append(report.Calls, entry)
	}
	for _, e := range data.Writes {
		entry := WriteEvent{
			ID:           e.ID,
			Call:         e.Call,
			Function:     e.Function,
			Offset:       e.Offset,
			Opcode:       e.Opcode,
			Target:       e.Target,
			Dst:          e.Dst,
			Length:       e.Length,
			Kind:         e.Kind,
			Committed:    e.Committed,
			Victims:      copyOrEmptyString(e.Victims),
			Address:      convertOrigin(e.Address),
			LengthOrigin: convertOrigin(e.LengthOrigin),
			Data:         convertOrigin(e.Data),
		}
		if e.HasSrc {
			src := e.Src
			entry.Src = &src
		}
		if e.HasInvalid {
			invalid := e.FirstInvalid
			entry.FirstInvalid = &invalid
			entry.Side = e.Side
		}
		if e.HasSourceAddr {
			origin := convertOrigin(e.SourceAddress)
			entry.SourceAddress = &origin
		}
		report.Writes = append(report.Writes, entry)
	}
	for _, o := range data.Objects {
		report.Objects = append(report.Objects, ObjectSnapshot{
			ID:    o.ID,
			Bytes: append([]byte(nil), o.Bytes...),
		})
	}
	return report
}

func convertOrigin(o interpreter.AnalysisOrigin) Origin {
	return Origin{
		Sources: copyOrEmptyString(o.Sources),
		Writes:  copyOrEmptyU64(o.Writes),
	}
}

// copyOrEmptyString returns a non-nil copy so empty sets marshal as [].
func copyOrEmptyString(in []string) []string {
	out := make([]string, len(in))
	copy(out, in)
	return out
}

// copyOrEmptyU64 returns a non-nil copy so empty sets marshal as [].
func copyOrEmptyU64(in []uint64) []uint64 {
	out := make([]uint64, len(in))
	copy(out, in)
	return out
}

// copyOrEmptyU32 returns a non-nil copy so empty sets marshal as [].
func copyOrEmptyU32(in []uint32) []uint32 {
	out := make([]uint32, len(in))
	copy(out, in)
	return out
}
