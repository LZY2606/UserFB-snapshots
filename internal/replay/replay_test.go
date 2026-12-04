package replay

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"

	"borrowcheck/internal/analyze"
	"borrowcheck/internal/lang"
)

func loadJSON(t *testing.T, rel string, v any) {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("..", "..", rel))
	if err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(b, v); err != nil {
		t.Fatal(err)
	}
}

func TestIndependentReplayMatchesAnalyzerAcrossValuations(t *testing.T) {
	var cases struct {
		Cases []struct {
			Name  string   `json:"name"`
			Input lang.Doc `json:"input"`
		} `json:"cases"`
	}
	loadJSON(t, filepath.Join("materials", "cases.json"), &cases)
	docs := map[string]*lang.Doc{}
	for _, c := range cases.Cases {
		d := c.Input
		docs[c.Name] = &d
	}
	var bp lang.Doc
	loadJSON(t, filepath.Join("materials", "borrow-program.json"), &bp)
	docs["borrow-program"] = &bp

	for name, doc := range docs {
		t.Run(name, func(t *testing.T) {
			res, err := analyze.Run(doc)
			if err != nil {
				t.Fatalf("analyze: %v", err)
			}
			// Every valuation: the standalone replayer must report the same
			// number of findings as the analyzer path summary.
			for _, p := range res.Paths {
				r, err := Run(doc, p.Assignment)
				if err != nil {
					t.Fatalf("replay valuation %d: %v", p.Index, err)
				}
				if len(r.Diagnostics) != p.Diagnostics {
					t.Fatalf("valuation %d: replay findings=%d analyzer=%d (replay %+v)",
						p.Index, len(r.Diagnostics), p.Diagnostics, r.Diagnostics)
				}
			}
			// Every aggregated diagnostic witness must be independently
			// reproduced by the witness-verification entry point.
			for _, d := range res.Diagnostics {
				w := d.Witness
				rr, err := ReplayWitness(doc, &WitnessInput{
					Assignment:  w.Assignment,
					ProgramHash: w.ProgramHash,
					LocPath:     d.Loc.Path,
					Code:        d.Code,
				}, d.Loc.Path, d.Code)
				if err != nil {
					t.Fatalf("ReplayWitness %s: %v", d.Loc.Path, err)
				}
				if !rr.Verified {
					t.Fatalf("witness for %s %s not verified by independent replayer: %+v",
						d.Loc.Path, d.Code, rr.Diagnostics)
				}
			}
		})
	}
}

func TestStaleWitnessRejected(t *testing.T) {
	var cases struct {
		Cases []struct {
			Name  string   `json:"name"`
			Input lang.Doc `json:"input"`
		} `json:"cases"`
	}
	loadJSON(t, filepath.Join("materials", "cases.json"), &cases)
	ce := cases.Cases[1].Input // counterexample
	res, err := analyze.Run(&ce)
	if err != nil {
		t.Fatal(err)
	}
	old := res.Diagnostics[0].Witness
	edited := ce
	edited.Program = append([]lang.Node{}, ce.Program...)
	edited.Program = append(edited.Program[:2], edited.Program[3:]...) // drop `mut p as c`

	_, err = ReplayWitness(&edited, &WitnessInput{
		Assignment:  old.Assignment,
		ProgramHash: old.ProgramHash,
		LocPath:     res.Diagnostics[0].Loc.Path,
		Code:        res.Diagnostics[0].Code,
	}, res.Diagnostics[0].Loc.Path, res.Diagnostics[0].Code)
	var stale *StaleError
	if err == nil || !asStaleTest(err, &stale) {
		t.Fatalf("expected StaleError, got %v", err)
	}
}

func asStaleTest(err error, target **StaleError) bool {
	for err != nil {
		if s, ok := err.(*StaleError); ok {
			*target = s
			return true
		}
		type unwrapper interface{ Unwrap() error }
		u, ok := err.(unwrapper)
		if !ok {
			return false
		}
		err = u.Unwrap()
	}
	return false
}
