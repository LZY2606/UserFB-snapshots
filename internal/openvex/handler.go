// Copyright 2024 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package openvex

import (
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"io"
	"slices"
	"strings"
	"time"

	"golang.org/x/vuln/internal/govulncheck"
	"golang.org/x/vuln/internal/osv"
)

type findingLevel int

const (
	invalid findingLevel = iota
	required
	imported
	called
)

type handler struct {
	w    io.Writer
	cfg  *govulncheck.Config
	sbom *govulncheck.SBOM
	osvs map[string]*osv.Entry
	// findings maps an OSV ID to the findings for that OSV, keyed by
	// the PURL of the vulnerable module. Each OSV can apply to several
	// modules (and to several versions of the same module), and the
	// evidence for each is tracked separately: a call stack for one
	// module must not discard module-level evidence for another.
	//
	// Within a PURL, only findings at the most precise level of
	// granularity available are kept. Findings are emitted repeatedly
	// as the scan learns more (module, then package, then symbol), so
	// less precise duplicates are superseded.
	findings map[string]map[string][]*govulncheck.Finding
}

func NewHandler(w io.Writer) *handler {
	return &handler{
		w:        w,
		osvs:     make(map[string]*osv.Entry),
		findings: make(map[string]map[string][]*govulncheck.Finding),
	}
}

func (h *handler) Config(cfg *govulncheck.Config) error {
	h.cfg = cfg
	return nil
}

func (h *handler) Progress(progress *govulncheck.Progress) error {
	return nil
}

func (h *handler) SBOM(s *govulncheck.SBOM) error {
	h.sbom = s
	return nil
}

func (h *handler) OSV(e *osv.Entry) error {
	h.osvs[e.ID] = e
	return nil
}

// foundAtLevel returns the level at which a specific finding is present in the
// scanned product.
func foundAtLevel(f *govulncheck.Finding) findingLevel {
	frame := f.Trace[0]
	if frame.Function != "" {
		return called
	}
	if frame.Package != "" {
		return imported
	}
	return required
}

// moreSpecific compares the precision of two findings and returns:
//   - -1 if f1 is more specific than f2,
//   - 1 if f2 is more specific than f1,
//   - 0 if they are at the same level.
//
// A call finding is more specific than a package finding, which in turn is
// more specific than a module finding.
func moreSpecific(f1, f2 *govulncheck.Finding) int {
	l1, l2 := foundAtLevel(f1), foundAtLevel(f2)
	switch {
	case l1 > l2:
		return -1
	case l2 > l1:
		return 1
	default:
		return 0
	}
}

func (h *handler) Finding(f *govulncheck.Finding) error {
	// Keep evidence per vulnerable artifact, identified by its PURL (module
	// path and version). One advisory can cover several modules, and the
	// same module can occur at several versions, so evidence for one must
	// not supersede evidence for another.
	byPurl := h.findings[f.OSV]
	if byPurl == nil {
		byPurl = make(map[string][]*govulncheck.Finding)
		h.findings[f.OSV] = byPurl
	}
	purl := purlFromFinding(f)

	fs := byPurl[purl]
	switch {
	case len(fs) == 0:
		fs = []*govulncheck.Finding{f}
	case moreSpecific(f, fs[0]) == -1:
		// The new finding is more specific for this artifact, so it
		// supersedes the less precise evidence already recorded.
		fs = []*govulncheck.Finding{f}
	case moreSpecific(f, fs[0]) == 0:
		// Same level of precision for this artifact: keep all evidence
		// (for example, several called symbols).
		fs = append(fs, f)
	}
	// Otherwise the new finding is less precise for this artifact and is
	// already represented.
	byPurl[purl] = fs
	return nil
}

// Flush is used to print the vex json to w.
// This is needed as vex is not streamed.
func (h *handler) Flush() error {
	doc := toVex(h)
	out, err := json.MarshalIndent(doc, "", "  ")
	if err != nil {
		return err
	}
	_, err = h.w.Write(out)
	return err
}

func toVex(h *handler) Document {
	doc := Document{
		Context:    ContextURI,
		Author:     DefaultAuthor,
		Timestamp:  time.Now().UTC(),
		Version:    1,
		Tooling:    Tooling,
		Statements: statements(h),
	}

	id := hashVex(doc)
	doc.ID = "govulncheck/vex:" + id
	return doc
}

// Given a slice of findings, returns those findings as a set of subcomponents
// that are unique per the vulnerable artifact's PURL.
func subcomponentSet(findings []*govulncheck.Finding) []Component {
	var scs []Component
	seen := make(map[string]bool)
	for _, f := range findings {
		purl := purlFromFinding(f)
		if !seen[purl] {
			scs = append(scs, Component{
				ID: purlFromFinding(f),
			})
			seen[purl] = true
		}
	}
	return scs
}

// statements combines all OSVs found by govulncheck and generates the list of
// vex statements with the proper affected level and justification to match the
// openVex specification.
//
// Each advisory is assessed per vulnerable artifact (PURL): the evidence
// recorded for a module at one version determines only that artifact's status.
// Artifacts that end up with the same status and justification are placed in
// the same statement; artifacts with a different status (or reason) get their
// own statement, so that no evidence is dropped merely because another module
// had more detailed evidence.
func statements(h *handler) []Statement {
	var scanLevel findingLevel
	switch h.cfg.ScanLevel {
	case govulncheck.ScanLevelModule:
		scanLevel = required
	case govulncheck.ScanLevelPackage:
		scanLevel = imported
	case govulncheck.ScanLevelSymbol:
		scanLevel = called
	}

	var statements []Statement
	for id, osv := range h.osvs {
		// if there are no findings emitted for a given OSV that means that
		// the vulnerable module is not required at a vulnerable version.
		byPurl := h.findings[id]
		if len(byPurl) == 0 {
			continue
		}
		description := osv.Summary
		if description == "" {
			description = osv.Details
		}

		// Group subcomponents by the status and justification their
		// evidence implies. Iterate PURLs in sorted order so that the
		// result does not depend on the order findings arrived in.
		purls := make([]string, 0, len(byPurl))
		for purl := range byPurl {
			purls = append(purls, purl)
		}
		slices.Sort(purls)

		type statusKey struct {
			status        string
			justification string
		}
		var order []statusKey
		groups := make(map[statusKey][]Component)
		for _, purl := range purls {
			findings := byPurl[purl]

			// Findings for a PURL are guaranteed to be at the same
			// level, so we can just check the first element.
			fLevel := foundAtLevel(findings[0])
			key := statusKey{status: StatusAffected}
			if fLevel < scanLevel {
				key.status = StatusNotAffected
				key.justification = JustificationNotPresent
				// We only reach this case if running in symbol mode
				if fLevel == imported {
					key.justification = JustificationNotExecuted
				}
			}
			if _, ok := groups[key]; !ok {
				order = append(order, key)
			}
			groups[key] = append(groups[key], subcomponentSet(findings)...)
		}

		for _, key := range order {
			s := Statement{
				Vulnerability: Vulnerability{
					ID:          fmt.Sprintf("https://pkg.go.dev/vuln/%s", id),
					Name:        id,
					Description: description,
					Aliases:     osv.Aliases,
				},
				Products: []Product{
					{
						Component:     Component{ID: DefaultPID},
						Subcomponents: groups[key],
					},
				},
				Status: key.status,
			}
			if key.status == StatusNotAffected {
				s.ImpactStatement = Impact
				s.Justification = key.justification
			}
			statements = append(statements, s)
		}
	}

	slices.SortFunc(statements, func(a, b Statement) int {
		if c := strings.Compare(a.Vulnerability.ID, b.Vulnerability.ID); c != 0 {
			return c
		}
		// Statements for the same vulnerability are grouped by status
		// and justification; sort on those too so the order does not
		// depend on map iteration.
		if c := strings.Compare(a.Status, b.Status); c != 0 {
			return c
		}
		return strings.Compare(a.Justification, b.Justification)
	})
	return statements
}

func hashVex(doc Document) string {
	// json.Marshal should never error here (because of the structure of Document).
	// If an error does occur, it won't be a jsonerror, but instead a panic
	d := Document{
		Context:    doc.Context,
		ID:         doc.ID,
		Author:     doc.Author,
		Version:    doc.Version,
		Tooling:    doc.Tooling,
		Statements: doc.Statements,
	}
	out, err := json.Marshal(d)
	if err != nil {
		panic(err)
	}
	return fmt.Sprintf("%x", sha256.Sum256(out))
}
