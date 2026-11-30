// Copyright 2024 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package openvex

import (
	"bytes"
	"encoding/json"
	"strings"
	"testing"

	"golang.org/x/vuln/internal/govulncheck"
	"golang.org/x/vuln/task_support/taskcheck"
)

const taskConfigSymbol = `{"config":{"scan_level":"symbol"}}
`
const taskConfigModule = `{"config":{"scan_level":"module"}}
`

func taskOSV(id, summary string, aliases ...string) string {
	entry := map[string]any{"id": id, "summary": summary}
	if len(aliases) > 0 {
		entry["aliases"] = aliases
	}
	msg, err := json.Marshal(map[string]any{"osv": entry})
	if err != nil {
		panic(err)
	}
	return string(msg) + "\n"
}

type taskFrame struct {
	module   string
	version  string
	pkg      string
	function string
}

func taskFinding(osv string, frames ...taskFrame) string {
	trace := make([]map[string]string, 0, len(frames))
	for _, f := range frames {
		frame := map[string]string{"module": f.module, "version": f.version}
		if f.pkg != "" {
			frame["package"] = f.pkg
		}
		if f.function != "" {
			frame["function"] = f.function
		}
		trace = append(trace, frame)
	}
	msg, err := json.Marshal(map[string]any{"finding": map[string]any{"osv": osv, "trace": trace}})
	if err != nil {
		panic(err)
	}
	return string(msg) + "\n"
}

// taskDecode feeds a raw scan stream through the public entry points and
// returns both the parsed document and its exact serialized bytes.
func taskDecode(t *testing.T, stream string) (Document, []byte) {
	t.Helper()
	var out bytes.Buffer
	h := NewHandler(&out)
	if err := govulncheck.HandleJSON(strings.NewReader(stream), h); err != nil {
		t.Fatalf("HandleJSON: %v", err)
	}
	if err := h.Flush(); err != nil {
		t.Fatalf("Flush: %v", err)
	}
	var doc Document
	if err := json.Unmarshal(out.Bytes(), &doc); err != nil {
		t.Fatalf("unmarshal output: %v", err)
	}
	return doc, out.Bytes()
}

// taskStatuses maps each subcomponent PURL to the status and justification of
// the statement that contains it.
func taskStatuses(doc Document) map[string][2]string {
	got := map[string][2]string{}
	for _, s := range doc.Statements {
		for _, p := range s.Products {
			for _, sc := range p.Subcomponents {
				if _, seen := got[sc.ID]; !seen {
					got[sc.ID] = [2]string{s.Status, s.Justification}
				}
			}
		}
	}
	return got
}

func TestTaskRegression(t *testing.T) {
	const adv = "LOCAL-VEX-0042"
	const moduleOnly = "example.invalid/moduleonly"
	const symbolCalled = "example.invalid/symbolcalled"
	const importedOnly = "example.invalid/importedonly"

	symbolFinding := taskFinding(adv, taskFrame{
		module: symbolCalled, version: "v1.2.3",
		pkg: symbolCalled + "/pkg", function: "Run",
	})
	importedFinding := taskFinding(adv, taskFrame{
		module: importedOnly, version: "v0.9.0",
		pkg: importedOnly + "/pkg",
	})
	moduleFinding := taskFinding(adv, taskFrame{
		module: moduleOnly, version: "v0.4.0",
	})
	osvMeta := taskOSV(adv, "Fictional advisory spanning several modules", "CVE-0000-0001", "GHSA-0000-0000")

	symPurl := "pkg:golang/example.invalid%2Fsymbolcalled@v1.2.3"
	modPurl := "pkg:golang/example.invalid%2Fmoduleonly@v0.4.0"
	impPurl := "pkg:golang/example.invalid%2Fimportedonly@v0.9.0"

	taskcheck.Run(t, func(c *taskcheck.C) {
		// Root-level assertions: a combined stream decodes through the
		// public entry points and yields a content-addressed document that
		// retains every module's evidence.
		combined := taskConfigSymbol + osvMeta + symbolFinding + importedFinding + moduleFinding
		doc, _ := taskDecode(t, combined)
		c.Check(len(doc.Statements) == 3, "combined stream must keep every status group, got %+v", doc.Statements)
		c.Check(strings.HasPrefix(doc.ID, "govulncheck/vex:"), "document ID must be content-addressed, got %q", doc.ID)
		again, _ := taskDecode(t, combined)
		c.Check(doc.ID == again.ID, "identical streams must yield identical document IDs: %q vs %q", doc.ID, again.ID)
		c.Check(taskSubcomponentCount(doc) == 3, "combined stream must retain all three subcomponents, got %d", taskSubcomponentCount(doc))

		t.Run("symbol and module evidence coexist", func(t *testing.T) {
			taskcheck.Run(t, func(c *taskcheck.C) {
				// One advisory, one module with a call stack and one module
				// with only dependency evidence.
				stream := taskConfigSymbol + osvMeta + symbolFinding + moduleFinding
				doc, _ := taskDecode(t, stream)

				statuses := taskStatuses(doc)
				c.Check(len(statuses) == 2, "both subcomponents must be present, got %+v", statuses)
				c.Check(statuses[symPurl][0] == StatusAffected,
					"called symbol must be affected, got %+v", statuses[symPurl])
				c.Check(statuses[modPurl][0] == StatusNotAffected,
					"module-only evidence must remain not_affected, got %+v", statuses[modPurl])
				c.Check(statuses[modPurl][1] == JustificationNotPresent,
					"module-only evidence keeps vulnerable_code_not_present, got %q", statuses[modPurl][1])
				c.Check(len(doc.Statements) == 2,
					"distinct statuses must yield distinct statements, got %+v", doc.Statements)
			})
		})

		t.Run("same module at two versions", func(t *testing.T) {
			taskcheck.Run(t, func(c *taskcheck.C) {
				const dup = "example.invalid/dup"
				called := taskFinding(adv, taskFrame{
					module: dup, version: "v2.0.0", pkg: dup + "/pkg", function: "Execute",
				})
				moduleLevel := taskFinding(adv, taskFrame{
					module: dup, version: "v1.0.0",
				})
				// Module-level evidence for v1.0.0 arrives before and after
				// the call evidence for v2.0.0; neither version may vanish.
				stream := taskConfigSymbol + osvMeta + moduleLevel + called + moduleLevel
				doc, _ := taskDecode(t, stream)

				newPurl := "pkg:golang/example.invalid%2Fdup@v2.0.0"
				oldPurl := "pkg:golang/example.invalid%2Fdup@v1.0.0"
				statuses := taskStatuses(doc)
				c.Check(len(statuses) == 2, "both versions must be reported, got %+v", statuses)
				c.Check(statuses[newPurl][0] == StatusAffected,
					"v2.0.0 with called symbol must be affected, got %+v", statuses)
				c.Check(statuses[oldPurl][0] == StatusNotAffected,
					"v1.0.0 with module-level evidence must be not_affected, got %+v", statuses)
				c.Check(len(doc.Statements) == 2,
					"distinct statuses must yield distinct statements, got %+v", doc.Statements)
			})
		})

		t.Run("status and reason grouping", func(t *testing.T) {
			taskcheck.Run(t, func(c *taskcheck.C) {
				// Under a symbol scan: called is affected, imported is
				// not_affected/vulnerable_code_not_in_execute_path, and
				// module-only evidence is not_affected/vulnerable_code_not_present.
				secondCalled := taskFinding(adv, taskFrame{
					module: "example.invalid/secondcalled", version: "v3.0.0",
					pkg: "example.invalid/secondcalled/pkg", function: "Start",
				})
				stream := taskConfigSymbol + osvMeta +
					symbolFinding + importedFinding + moduleFinding + secondCalled
				doc, _ := taskDecode(t, stream)

				c.Check(len(doc.Statements) == 3,
					"expected three statements (affected, not_executed, not_present), got %+v", doc.Statements)

				byReason := map[string][]string{}
				for _, s := range doc.Statements {
					var ids []string
					for _, p := range s.Products {
						for _, sc := range p.Subcomponents {
							ids = append(ids, sc.ID)
						}
					}
					key := s.Status
					if s.Justification != "" {
						key += "|" + s.Justification
					}
					byReason[key] = append(byReason[key], ids...)
				}
				c.Check(len(byReason[StatusAffected]) == 2,
					"affected statement must hold both called modules, got %+v", byReason)
				c.Check(len(byReason[StatusNotAffected+"|"+JustificationNotExecuted]) == 1,
					"imported evidence must be grouped separately, got %+v", byReason)
				c.Check(taskStatuses(doc)[impPurl][1] == JustificationNotExecuted,
					"imported-only module must carry vulnerable_code_not_in_execute_path, got %+v",
					taskStatuses(doc)[impPurl])
				c.Check(len(byReason[StatusNotAffected+"|"+JustificationNotPresent]) == 1,
					"module-only evidence must be grouped separately, got %+v", byReason)
			})
		})

		t.Run("order duplicates and metadata position", func(t *testing.T) {
			taskcheck.Run(t, func(c *taskcheck.C) {
				forward := taskConfigSymbol + osvMeta + symbolFinding + importedFinding + moduleFinding
				reversed := taskConfigSymbol +
					moduleFinding + importedFinding + symbolFinding +
					symbolFinding + osvMeta + importedFinding + moduleFinding + osvMeta
				// Advisory metadata for the same ID also appears before any
				// finding, interleaved, and after the last finding.
				interleaved := taskConfigSymbol + osvMeta + symbolFinding + osvMeta +
					importedFinding + moduleFinding + osvMeta

				first, firstJSON := taskDecode(t, forward)
				second, secondJSON := taskDecode(t, reversed)
				third, thirdJSON := taskDecode(t, interleaved)

				c.Check(first.ID == second.ID,
					"duplicate/reordered findings changed document ID: %q vs %q", first.ID, second.ID)
				c.Check(first.ID == third.ID,
					"metadata position changed document ID: %q vs %q", first.ID, third.ID)
				c.Check(len(first.Statements) == len(second.Statements) &&
					len(first.Statements) == len(third.Statements),
					"statement count changed with input order: %d %d %d",
					len(first.Statements), len(second.Statements), len(third.Statements))

				c.Check(taskStatementShape(first) == taskStatementShape(second),
					"reordering changed statement sequence:\n%s\n%s",
					taskStatementShape(first), taskStatementShape(second))
				c.Check(taskStatementShape(first) == taskStatementShape(third),
					"metadata position changed statement sequence:\n%s\n%s",
					taskStatementShape(first), taskStatementShape(third))

				// The serialized documents differ only by the wall-clock
				// timestamp; everything else must be identical.
				stripped := taskBytesWithoutTimestamp(t, firstJSON)
				c.Check(stripped == taskBytesWithoutTimestamp(t, secondJSON),
					"reordering changed serialized document content")
				c.Check(stripped == taskBytesWithoutTimestamp(t, thirdJSON),
					"metadata position changed serialized document content")
			})
		})

		t.Run("scan level mapping", func(t *testing.T) {
			taskcheck.Run(t, func(c *taskcheck.C) {
				// In a module-level scan, module-level evidence is affected.
				moduleDoc, _ := taskDecode(t, taskConfigModule+osvMeta+moduleFinding)
				c.Check(len(moduleDoc.Statements) == 1 && moduleDoc.Statements[0].Status == StatusAffected,
					"module scan with module evidence must be affected, got %+v", moduleDoc.Statements)

				// In a symbol-level scan, the same evidence is not_affected.
				symbolDoc, _ := taskDecode(t, taskConfigSymbol+osvMeta+moduleFinding)
				c.Check(len(symbolDoc.Statements) == 1 && symbolDoc.Statements[0].Status == StatusNotAffected,
					"symbol scan with module evidence must be not_affected, got %+v", symbolDoc.Statements)
			})
		})

		t.Run("single component and no findings remain compatible", func(t *testing.T) {
			taskcheck.Run(t, func(c *taskcheck.C) {
				single, _ := taskDecode(t, taskConfigSymbol+osvMeta+symbolFinding)
				c.Check(len(single.Statements) == 1,
					"single component must produce one statement, got %+v", single.Statements)
				c.Check(len(single.Statements[0].Products) == 1 &&
					len(single.Statements[0].Products[0].Subcomponents) == 1,
					"single component statement shape changed: %+v", single.Statements)
				c.Check(single.Statements[0].Products[0].Subcomponents[0].ID == symPurl,
					"unexpected PURL: %+v", single.Statements)

				empty, _ := taskDecode(t, taskConfigSymbol+osvMeta)
				c.Check(len(empty.Statements) == 0,
					"no findings must yield no statements, got %+v", empty.Statements)
				c.Check(strings.HasPrefix(empty.ID, "govulncheck/vex:"),
					"document ID prefix changed: %q", empty.ID)
			})
		})
	})
}

// taskSubcomponentCount returns the number of subcomponents across a document.
func taskSubcomponentCount(doc Document) int {
	n := 0
	for _, s := range doc.Statements {
		for _, p := range s.Products {
			n += len(p.Subcomponents)
		}
	}
	return n
}

// taskStatementShape is a compact, fully deterministic rendering of the
// statement sequence used to compare documents produced from reordered input.
func taskStatementShape(doc Document) string {
	var b strings.Builder
	for _, s := range doc.Statements {
		b.WriteString(s.Vulnerability.Name)
		b.WriteString("|")
		b.WriteString(s.Status)
		b.WriteString("|")
		b.WriteString(s.Justification)
		for _, p := range s.Products {
			b.WriteString("|")
			b.WriteString(p.ID)
			for _, sc := range p.Subcomponents {
				b.WriteString(",")
				b.WriteString(sc.ID)
			}
		}
		b.WriteString("\n")
	}
	return b.String()
}

// taskBytesWithoutTimestamp removes the document timestamp before comparing
// serialized output, since it is the only wall-clock dependent field.
func taskBytesWithoutTimestamp(t *testing.T, data []byte) string {
	t.Helper()
	var raw map[string]json.RawMessage
	if err := json.Unmarshal(data, &raw); err != nil {
		t.Fatalf("unmarshal raw document: %v", err)
	}
	delete(raw, "timestamp")
	out, err := json.Marshal(raw)
	if err != nil {
		t.Fatalf("remarshal raw document: %v", err)
	}
	return string(out)
}
