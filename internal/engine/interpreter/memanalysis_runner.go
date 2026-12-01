package interpreter

import (
	"context"
	"fmt"
	"sort"

	"github.com/tetratelabs/wazero/api"
	"github.com/tetratelabs/wazero/internal/wasm"
)

// RunAnalysis compiles and instantiates the already-decoded, validated module
// under a private interpreter runtime, applies the input sources, executes the
// planned calls in order and returns the collected write events and final
// object snapshots. It is the interpreter-package half of memanalysis.Analyze.
//
// The module must satisfy the memanalysis restrictions (no imports, no start,
// no tables, one non-shared i32-only memory); the public package validates all
// of this before calling RunAnalysis.
func RunAnalysis(ctx context.Context, binaryWasm []byte, module *wasm.Module, plan *AnalysisPlan) (*AnalysisReportData, error) {
	features := api.CoreFeaturesV2

	analysis := newAnalysisState(plan, sortedObjectIDs(plan))
	engine := NewAnalysisEngine(features, analysis).(*engine)
	store := wasm.NewStore(features, engine)

	typeIDs, err := store.GetFunctionTypeIDs(module.TypeSection)
	if err != nil {
		return nil, err
	}

	module.BuildMemoryDefinitions()
	module.AssignModuleID(binaryWasm, nil, true)
	if err = engine.CompileModule(ctx, module, nil, true); err != nil {
		return nil, err
	}

	instance, err := store.Instantiate(ctx, module, "", nil, typeIDs)
	if err != nil {
		return nil, err
	}

	memory := instance.MemoryInstance
	analysis.memTags = make([]tag, len(memory.Buffer))
	analysis.globalTags = make([]tag, len(instance.Globals))

	// Inputs land after instantiation (and therefore after active data segments).
	for _, src := range plan.Sources {
		copy(memory.Buffer[src.Offset:], src.Bytes)
		for i := uint32(0); i < uint32(len(src.Bytes)); i++ {
			analysis.memTags[src.Offset+i] = tag{sources: []string{src.ID}}
		}
	}

	report := &AnalysisReportData{
		Calls:   []AnalysisCallResult{},
		Writes:  []AnalysisWriteEvent{},
		Objects: []AnalysisObjectSnapshot{},
	}

	for i, call := range plan.Calls {
		analysis.currentCall = uint32(i + 1)
		result := AnalysisCallResult{
			Call:    uint32(i + 1),
			Export:  call.Export,
			Results: []uint32{},
		}
		fn := instance.ExportedFunction(call.Export)
		if fn == nil {
			return nil, fmt.Errorf("memanalysis: call %d references missing export %q", i+1, call.Export)
		}
		rawResults, callErr := fn.Call(ctx, call.Args...)
		if callErr != nil {
			// Context cancellation aborts the whole analysis rather than being
			// recorded as a recoverable guest trap.
			if ctxErr := ctx.Err(); ctxErr != nil {
				return nil, ctxErr
			}
			result.Status = "trap"
			result.Trap = callErr.Error()
		} else {
			result.Status = "ok"
			for _, r := range rawResults {
				result.Results = append(result.Results, uint32(r))
			}
		}
		report.Calls = append(report.Calls, result)
	}

	for _, obj := range plan.Objects {
		snapshot := AnalysisObjectSnapshot{
			ID:    obj.ID,
			Bytes: append([]byte(nil), memory.Buffer[obj.Base:obj.Base+obj.Size]...),
		}
		report.Objects = append(report.Objects, snapshot)
	}
	sort.Slice(report.Objects, func(i, j int) bool { return report.Objects[i].ID < report.Objects[j].ID })
	report.Writes = analysis.events

	// Releasing the store also closes the module instance and its memory.
	if closeErr := store.CloseWithExitCode(ctx, 0); closeErr != nil {
		return nil, closeErr
	}
	if closeErr := engine.Close(); closeErr != nil {
		return nil, closeErr
	}
	return report, nil
}

// sortedObjectIDs returns the plan's object IDs in lexicographic order.
func sortedObjectIDs(plan *AnalysisPlan) []string {
	ids := make([]string, 0, len(plan.Objects))
	for _, o := range plan.Objects {
		ids = append(ids, o.ID)
	}
	sort.Strings(ids)
	return ids
}
