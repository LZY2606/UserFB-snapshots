// This file is part of CycloneDX Go
//
// Licensed under the Apache License, Version 2.0 (the “License”);
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an “AS IS” BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// SPDX-License-Identifier: Apache-2.0
// Copyright (c) OWASP Foundation. All Rights Reserved.

package vexscope

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"sort"
	"strings"
	"testing"
	"time"

	cdx "github.com/CycloneDX/cyclonedx-go"
	"github.com/CycloneDX/cyclonedx-go/task_support/taskcheck"
)

// Fixed audit clock and waiver window used by every fixture. The window is
// [auditTime-30d, auditTime] with both endpoints inclusive.
var (
	auditTime   = time.Date(2026, time.December, 3, 12, 0, 0, 0, time.UTC)
	validity    = 30 * 24 * time.Hour
	windowLow   = auditTime.Add(-validity) // 2026-11-03T12:00:00Z
	validAt     = "2026-11-20T08:30:00Z"
	boundLowAt  = "2026-11-03T12:00:00Z" // exactly windowLow
	boundHighAt = "2026-12-03T12:00:00Z" // exactly auditTime
	expiredAt   = "2026-10-01T00:00:00Z"
	futureAt    = "2026-12-20T00:00:00Z"
	badTimeAt   = "not-a-timestamp"
)

// Synthetic but format-valid SHA-256 digests (real SHA-256 over a seed so the
// values are complete 64-hex digests rather than hand-counted strings).
var (
	dWidget       = digestSeed("artifact-widget-v1")
	dSharedInv    = digestSeed("shared-ref-inventory-artifact")
	dSharedVex    = digestSeed("shared-ref-vex-artifact")
	dNested       = digestSeed("nested-lib-artifact")
	dDeep         = digestSeed("deep-lib-artifact")
	dTopLibDecoy  = digestSeed("top-level-lib-decoy")
	dDupInv1      = digestSeed("dup-inv-one")
	dDupInv2      = digestSeed("dup-inv-two")
	dConflictA    = digestSeed("conflict-hash-a")
	dConflictB    = digestSeed("conflict-hash-b")
	dUnauth       = digestSeed("unauth-artifact")
	dImpersonate  = digestSeed("impersonate-artifact")
	dExpired      = digestSeed("expired-artifact")
	dFuture       = digestSeed("future-artifact")
	dNoTime       = digestSeed("notime-artifact")
	dBadTime      = digestSeed("badtime-artifact")
	dNoJust       = digestSeed("nojust-artifact")
	dWrongState   = digestSeed("wrongstate-artifact")
	dConflictArt  = digestSeed("conflict-artifact")
	dOrphan       = digestSeed("orphan-artifact")
	dVexMiss      = digestSeed("vex-ref-missing-artifact")
	dBoundLow     = digestSeed("bound-low-artifact")
	dBoundHigh    = digestSeed("bound-high-artifact")
	dVexDupTarget = digestSeed("vex-dup-target-artifact")
	dDupVexA      = digestSeed("dup-vex-a")
	dDupVexB      = digestSeed("dup-vex-b")
)

func digestSeed(seed string) string {
	sum := sha256.Sum256([]byte(seed))
	return hex.EncodeToString(sum[:])
}

func h256(value string) cdx.Hash {
	return cdx.Hash{Algorithm: cdx.HashAlgoSHA256, Value: value}
}

func comp(ref, name string, hashes ...cdx.Hash) cdx.Component {
	c := cdx.Component{Type: cdx.ComponentTypeLibrary, BOMRef: ref, Name: name}
	if len(hashes) > 0 {
		c.Hashes = &hashes
	}
	return c
}

func vexBOM(comps []cdx.Component, vulns ...*cdx.Vulnerability) *cdx.BOM {
	b := cdx.NewBOM()
	if comps != nil {
		b.Components = &comps
	}
	if len(vulns) > 0 {
		values := make([]cdx.Vulnerability, len(vulns))
		for i, v := range vulns {
			values[i] = *v
		}
		b.Vulnerabilities = &values
	}
	return b
}

// waiverVuln builds the canonical fully-qualified not_affected statement.
func waiverVuln(id, namespace, affectRef, lastUpdated string) *cdx.Vulnerability {
	return &cdx.Vulnerability{
		ID:     id,
		Source: &cdx.Source{Name: namespace, URL: "https://advisories.example/" + id},
		Analysis: &cdx.VulnerabilityAnalysis{
			State:         cdx.IASNotAffected,
			Justification: cdx.ImpactAnalysisJustification("code_not_present"),
			LastUpdated:   lastUpdated,
		},
		Affects: &[]cdx.Affects{{Ref: affectRef}},
	}
}

type corpusDoc struct {
	label    string
	sourceID string
	bom      *cdx.BOM
}

type corpus struct {
	inventory *cdx.BOM
	findings  []Finding
	docs      []corpusDoc
	allowed   []string
}

// testFindings is the local issue table. Every scenario named in the task is
// represented here with its own advisory identity and inventory reference.
var testFindings = []Finding{
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0101", ComponentRef: "inv-widget"},             // refs differ, digest same (positive)
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0102", ComponentRef: "bound-low-ref"},          // lower time endpoint
	{Namespace: "GHSA", AdvisoryID: "GHSA-2026-BOUNDHIGH", ComponentRef: "bound-high-ref"},  // upper time endpoint
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0202", ComponentRef: "shared-ref"},             // same ref string, different digest
	{Namespace: "GHSA", AdvisoryID: "GHSA-2026-NESTED", ComponentRef: "nested-lib"},         // nested component, same name as root decoy
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0303", ComponentRef: "deep-lib"},               // two levels of nesting
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0404", ComponentRef: "dup-inv-ref"},            // duplicate bom-ref in inventory
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0405", ComponentRef: "vex-dup-target-ref"},     // duplicate bom-ref in VEX
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0406", ComponentRef: "conflict-hash-ref"},      // entity declares two SHA-256
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0407", ComponentRef: "no-hash-ref"},            // no digest at all
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0408", ComponentRef: "md5-only-ref"},           // only MD5 -> no SHA-256
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0409", ComponentRef: "bad-hash-ref"},           // malformed SHA-256
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0410", ComponentRef: "ghost-ref"},              // finding ref absent from inventory
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0505", ComponentRef: "unauth-ref"},             // document bound to unauthorized source
	{Namespace: "vendor-a", AdvisoryID: "VA-2026-0001", ComponentRef: "impersonate-ref"},    // self-filled source claims allowed id
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0606", ComponentRef: "expired-ref"},            // stale window (timeout)
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0707", ComponentRef: "future-ref"},             // future lastUpdated
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0808", ComponentRef: "missing-time-ref"},       // missing lastUpdated
	{Namespace: "CVE", AdvisoryID: "CVE-2026-0909", ComponentRef: "bad-time-ref"},           // unparseable lastUpdated
	{Namespace: "CVE", AdvisoryID: "CVE-2026-1010", ComponentRef: "no-just-ref"},            // missing justification
	{Namespace: "CVE", AdvisoryID: "CVE-2026-1111", ComponentRef: "wrong-state-ref"},        // state is not not_affected
	{Namespace: "CVE", AdvisoryID: "CVE-2026-1212", ComponentRef: "conflict-artifact-ref"},  // trusted evidence conflict
	{Namespace: "CVE", AdvisoryID: "CVE-2026-9999", ComponentRef: "orphan-ref"},             // no VEX advisory identity
	{Namespace: "CVE", AdvisoryID: "CVE-2026-1313", ComponentRef: "vex-missing-target-ref"}, // VEX affect ref unresolved
}

func buildCorpus() *corpus {
	// --- Inventory BOM: root components plus a nested tree with same names. ---
	nestedLib := comp("nested-lib", "lib", h256(dNested))
	deepLib := comp("deep-lib", "lib", h256(dDeep))
	middleSvc := comp("mid-svc", "middle-service")
	middleSvc.Components = &[]cdx.Component{nestedLib, deepLib}
	appRoot := comp("app-root", "acme-app")
	appRoot.Components = &[]cdx.Component{middleSvc}

	inventory := cdx.NewBOM()
	inventory.Components = &[]cdx.Component{
		comp("inv-widget", "widget", h256(dWidget)),
		comp("shared-ref", "shared-widget", h256(dSharedInv)),
		appRoot,
		comp("top-lib", "lib", h256(dTopLibDecoy)), // same name "lib" at root level
		comp("dup-inv-ref", "dup-one", h256(dDupInv1)),
		comp("dup-inv-ref", "dup-two", h256(dDupInv2)), // duplicate bom-ref
		comp("conflict-hash-ref", "conflicting-entity", h256(dConflictA), h256(dConflictB)),
		comp("no-hash-ref", "no-digest-entity"),
		comp("md5-only-ref", "md5-only-entity", cdx.Hash{Algorithm: cdx.HashAlgoMD5, Value: "d41d8cd98f00b204e9800998ecf8427e"}),
		comp("bad-hash-ref", "bad-digest-entity", h256("deadbeef")),
		comp("conflict-artifact-ref", "conflict-art", h256(dConflictArt)),
		comp("unauth-ref", "unauth-widget", h256(dUnauth)),
		comp("impersonate-ref", "imp-widget", h256(dImpersonate)),
		comp("expired-ref", "expired-widget", h256(dExpired)),
		comp("future-ref", "future-widget", h256(dFuture)),
		comp("missing-time-ref", "notime-widget", h256(dNoTime)),
		comp("bad-time-ref", "badtimer-widget", h256(dBadTime)),
		comp("no-just-ref", "nojust-widget", h256(dNoJust)),
		comp("wrong-state-ref", "wrongstate-widget", h256(dWrongState)),
		comp("orphan-ref", "orphan-widget", h256(dOrphan)),
		comp("vex-missing-target-ref", "vex-missing-target", h256(dVexMiss)),
		comp("bound-low-ref", "bound-low-widget", h256(dBoundLow)),
		comp("bound-high-ref", "bound-high-widget", h256(dBoundHigh)),
		comp("vex-dup-target-ref", "vex-dup-target", h256(dVexDupTarget)),
	}

	// --- VEX documents, each with a host-bound source identifier. ---
	docs := []corpusDoc{
		{
			label: "vex/positive.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("vex-widget-ref", "widget-vex", h256(dWidget))},
				waiverVuln("CVE-2026-0101", "CVE", "vex-widget-ref", validAt)),
		},
		{
			label: "vex/bound-low.xml", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("bound-low-vex", "bound-low", h256(dBoundLow))},
				waiverVuln("CVE-2026-0102", "CVE", "bound-low-vex", boundLowAt)),
		},
		{
			label: "vex/bound-high.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("bound-high-vex", "bound-high", h256(dBoundHigh))},
				waiverVuln("GHSA-2026-BOUNDHIGH", "GHSA", "bound-high-vex", boundHighAt)),
		},
		{
			// Same reference string as the inventory component but a different
			// digest: the cross-document string comparison trap.
			label: "vex/same-ref-diff-digest.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("shared-ref", "shared-widget-vex", h256(dSharedVex))},
				waiverVuln("CVE-2026-0202", "CVE", "shared-ref", validAt)),
		},
		{
			// Nested target named "lib"; a root-level decoy is also named "lib".
			label: "vex/nested-same-name.json", sourceID: "vendor-a",
			bom: func() *cdx.BOM {
				vexNested := comp("vex-nested-lib", "lib", h256(dNested))
				vexAppRoot := comp("vex-app-root", "vendor-app")
				vexAppRoot.Components = &[]cdx.Component{vexNested}
				vexTopLib := comp("vex-top-lib", "lib", h256(dTopLibDecoy))
				return vexBOM([]cdx.Component{vexAppRoot, vexTopLib},
					waiverVuln("GHSA-2026-NESTED", "GHSA", "vex-nested-lib", validAt))
			}(),
		},
		{
			label: "vex/deep-nested.xml", sourceID: "vendor-a",
			bom: func() *cdx.BOM {
				vexDeep := comp("vex-deep-lib", "lib", h256(dDeep))
				vexMid := comp("vex-mid", "middle")
				vexMid.Components = &[]cdx.Component{vexDeep}
				vexApp2 := comp("vex-app-2", "vendor-app-2")
				vexApp2.Components = &[]cdx.Component{vexMid}
				return vexBOM([]cdx.Component{vexApp2},
					waiverVuln("CVE-2026-0303", "CVE", "vex-deep-lib", validAt))
			}(),
		},
		{
			// Identity candidate for the inventory-side duplicate-ref finding.
			label: "vex/dup-inv-candidate.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("dup-inv-vex-ref", "dup-candidate", h256(dDupInv1))},
				waiverVuln("CVE-2026-0404", "CVE", "dup-inv-vex-ref", validAt)),
		},
		{
			// The VEX affect ref itself is ambiguous: two components share it.
			label: "vex/dup-vex-ref.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{
				comp("vex-dup-ref", "dup-vex-a", h256(dDupVexA)),
				comp("vex-dup-ref", "dup-vex-b", h256(dDupVexB)),
			}, waiverVuln("CVE-2026-0405", "CVE", "vex-dup-ref", validAt)),
		},
		{
			// Content is a perfect waiver, but the host-bound source is not allowed.
			label: "vex/unauthorized-source.json", sourceID: "untrusted-supplier",
			bom: vexBOM([]cdx.Component{comp("unauth-vex-ref", "unauth", h256(dUnauth))},
				waiverVuln("CVE-2026-0505", "CVE", "unauth-vex-ref", validAt)),
		},
		{
			// The document self-fills Vulnerability.Source.Name with an id that
			// happens to be allowlisted; the host binding is a rogue feed.
			label: "vex/self-source-impersonation.json", sourceID: "rogue-feed",
			bom: vexBOM([]cdx.Component{comp("imp-vex-target", "imp", h256(dImpersonate))},
				&cdx.Vulnerability{
					ID:     "VA-2026-0001",
					Source: &cdx.Source{Name: "vendor-a", URL: "https://vendor-a.example/vex"},
					Analysis: &cdx.VulnerabilityAnalysis{
						State:         cdx.IASNotAffected,
						Justification: cdx.ImpactAnalysisJustification("code_not_present"),
						LastUpdated:   validAt,
					},
					Affects: &[]cdx.Affects{{Ref: "imp-vex-target"}},
				}),
		},
		{
			label: "vex/expired.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("expired-vex", "exp", h256(dExpired))},
				waiverVuln("CVE-2026-0606", "CVE", "expired-vex", expiredAt)),
		},
		{
			label: "vex/future.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("future-vex", "future", h256(dFuture))},
				waiverVuln("CVE-2026-0707", "CVE", "future-vex", futureAt)),
		},
		{
			label: "vex/missing-time.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("missing-time-vex", "notime", h256(dNoTime))},
				waiverVuln("CVE-2026-0808", "CVE", "missing-time-vex", "")),
		},
		{
			label: "vex/bad-time.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("bad-time-vex", "badtimer", h256(dBadTime))},
				waiverVuln("CVE-2026-0909", "CVE", "bad-time-vex", badTimeAt)),
		},
		{
			label: "vex/no-justification.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("no-just-vex", "nojust", h256(dNoJust))},
				&cdx.Vulnerability{
					ID:     "CVE-2026-1010",
					Source: &cdx.Source{Name: "CVE"},
					Analysis: &cdx.VulnerabilityAnalysis{
						State:       cdx.IASNotAffected,
						LastUpdated: validAt,
					},
					Affects: &[]cdx.Affects{{Ref: "no-just-vex"}},
				}),
		},
		{
			label: "vex/wrong-state.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("wrong-state-vex", "wrongstate", h256(dWrongState))},
				&cdx.Vulnerability{
					ID:     "CVE-2026-1111",
					Source: &cdx.Source{Name: "CVE"},
					Analysis: &cdx.VulnerabilityAnalysis{
						State:         cdx.IASFalsePositive,
						Justification: cdx.ImpactAnalysisJustification("accepted_with_workaround"),
						LastUpdated:   validAt,
					},
					Affects: &[]cdx.Affects{{Ref: "wrong-state-vex"}},
				}),
		},
		{
			// Conflict side A: trusted, in-window, waivable not_affected.
			label: "vex/conflict-waiver.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("conflict-vex-target", "conflict-art-vex", h256(dConflictArt))},
				waiverVuln("CVE-2026-1212", "CVE", "conflict-vex-target", "2026-11-25T10:00:00Z")),
		},
		{
			// Conflict side B: a second trusted source, same window and artifact,
			// explicitly affected (exploitable state + affected version status).
			label: "vex/conflict-affected.xml", sourceID: "vendor-b",
			bom: vexBOM([]cdx.Component{comp("conflict-vex-target-2", "conflict-art-vex-2", h256(dConflictArt))},
				&cdx.Vulnerability{
					ID:     "CVE-2026-1212",
					Source: &cdx.Source{Name: "CVE", URL: "https://advisories.example/CVE-2026-1212"},
					Analysis: &cdx.VulnerabilityAnalysis{
						State:       cdx.IASExploitable,
						LastUpdated: "2026-11-26T10:00:00Z",
					},
					Affects: &[]cdx.Affects{{
						Ref: "conflict-vex-target-2",
						Range: &[]cdx.AffectedVersions{{
							Range:  "vers:generic/*",
							Status: cdx.VulnerabilityStatusAffected,
						}},
					}},
				}),
		},
		{
			// Advisory identity matches but the affect ref is absent from this VEX doc.
			label: "vex/ref-unresolved.json", sourceID: "vendor-a",
			bom: vexBOM([]cdx.Component{comp("some-other-vex-component", "other", h256(dVexMiss))},
				waiverVuln("CVE-2026-1313", "CVE", "ghost-vex-ref", validAt)),
		},
	}

	return &corpus{
		inventory: inventory,
		findings:  testFindings,
		docs:      docs,
		allowed:   []string{"vendor-a", "vendor-b"},
	}
}

func TestVEXScopeAudit(t *testing.T) {
	t.Helper()
	taskcheck.Run(t, func(c *taskcheck.C) {
		runAuditRegression(c)
	})
}

func runAuditRegression(c *taskcheck.C) {
	// Entry validation.
	if _, err := Audit(Config{}); err == nil {
		c.Check(false, "Audit with empty config must return an error")
	} else {
		c.Check(true, "empty config rejected: %v", err)
	}
	if _, err := Audit(Config{Inventory: cdx.NewBOM(), AuditTime: auditTime, Validity: validity}); err != nil {
		c.Check(false, "valid minimal config must not error: %v", err)
	}
	if _, err := Audit(Config{Inventory: cdx.NewBOM(), AuditTime: auditTime, Validity: 0}); err == nil {
		c.Check(false, "non-positive validity must be rejected")
	}

	corpus := buildCorpus()

	// The whole scenario corpus is run through BOTH library read entry points:
	// fixtures are constructed as BOM values, serialised with the library
	// encoder and decoded again with cdx.NewBOMDecoder for JSON and XML.
	for _, format := range []cdx.BOMFileFormat{cdx.BOMFileFormatJSON, cdx.BOMFileFormatXML} {
		label := formatName(format)
		report, inventoryDecoded, docsDecoded := runCorpus(c, corpus, format)
		checkWorld(c, report, label)
		checkReversal(c, corpus, report, inventoryDecoded, docsDecoded, label)
	}

	// Hand-written manifest text decoded directly through the library readers,
	// covering the headline cross-document reference/digest trap in JSON and
	// XML syntax plus a literal JSON positive.
	runRawManifestChecks(c)

	// Host-binding authority and read-only behaviour on a reused document.
	runSourceSwitchChecks(c)
	runReadOnlyCheck(c)
}

func formatName(f cdx.BOMFileFormat) string {
	if f == cdx.BOMFileFormatXML {
		return "xml"
	}
	return "json"
}

// decodeRoundTrip serialises b with the library encoder and decodes the bytes
// with the library reader for the given format.
func decodeRoundTrip(c *taskcheck.C, b *cdx.BOM, format cdx.BOMFileFormat) *cdx.BOM {
	var buf bytes.Buffer
	encoder := cdx.NewBOMEncoder(&buf, format)
	if format == cdx.BOMFileFormatXML {
		if err := encoder.EncodeVersion(b, cdx.SpecVersion1_6); err != nil {
			c.Check(false, "XML encode fixture: %v", err)
			return nil
		}
	} else if err := encoder.Encode(b); err != nil {
		c.Check(false, "JSON encode fixture: %v", err)
		return nil
	}
	out := cdx.NewBOM()
	if err := cdx.NewBOMDecoder(&buf, format).Decode(out); err != nil {
		c.Check(false, "%s decode fixture: %v", formatName(format), err)
		return nil
	}
	return out
}

func decodeRaw(c *taskcheck.C, text string, format cdx.BOMFileFormat) *cdx.BOM {
	out := cdx.NewBOM()
	if err := cdx.NewBOMDecoder(strings.NewReader(text), format).Decode(out); err != nil {
		c.Check(false, "raw %s manifest decode: %v", formatName(format), err)
		return nil
	}
	return out
}

func runCorpus(c *taskcheck.C, corp *corpus, format cdx.BOMFileFormat) (*Report, *cdx.BOM, []Document) {
	inv := decodeRoundTrip(c, corp.inventory, format)
	docs := make([]Document, 0, len(corp.docs))
	for _, d := range corp.docs {
		b := decodeRoundTrip(c, d.bom, format)
		docs = append(docs, Document{SourceID: d.sourceID, Location: d.label, BOM: b})
	}
	report, err := Audit(Config{
		Inventory:      inv,
		Findings:       corp.findings,
		Documents:      docs,
		AllowedSources: corp.allowed,
		AuditTime:      auditTime,
		Validity:       validity,
	})
	c.Check(err == nil, "[%s] Audit returned error: %v", formatName(format), err)
	c.Check(report != nil && len(report.Results) == len(corp.findings),
		"[%s] report must contain one result per finding (%d)", formatName(format), len(corp.findings))
	if report != nil {
		c.Check(report.WindowStart.Equal(windowLow), "[%s] window start must be auditTime-validity", formatName(format))
	}
	return report, inv, docs
}

func resultByID(c *taskcheck.C, rep *Report, advisoryID string) *FindingResult {
	for _, r := range rep.Results {
		if r.Finding.AdvisoryID == advisoryID {
			return r
		}
	}
	c.Check(false, "report missing result for advisory %s", advisoryID)
	return nil
}

func checkStatus(c *taskcheck.C, tag string, r *FindingResult, want Status) {
	id := "<nil>"
	if r != nil {
		id = r.Finding.AdvisoryID
	}
	c.Check(r != nil && r.Status == want, "[%s] %s status=%q want %q (reasons=%v)",
		tag, id, safeStatus(r), want, reasonStrings(safeReasons(r)))
}

func safeStatus(r *FindingResult) Status {
	if r == nil {
		return ""
	}
	return r.Status
}

func safeReasons(r *FindingResult) []Reason {
	if r == nil {
		return nil
	}
	return r.Reasons
}

func checkReasons(c *taskcheck.C, tag string, r *FindingResult, want ...Reason) {
	c.Check(r != nil, "[%s] result nil", tag)
	if r == nil {
		return
	}
	got := canonicalReasons(r.Reasons)
	wantCanonical := canonicalReasons(want)
	c.Check(reasonSetsEqual(got, wantCanonical),
		"[%s] %s reasons=%v want %v", tag, r.Finding.AdvisoryID, reasonStrings(got), reasonStrings(wantCanonical))
}

func reasonStrings(codes []Reason) []string {
	out := make([]string, 0, len(codes))
	for _, code := range codes {
		out = append(out, string(code))
	}
	return out
}

func reasonSetsEqual(a, b []Reason) bool {
	if len(a) != len(b) {
		return false
	}
	seen := make(map[Reason]int)
	for _, code := range a {
		seen[code]++
	}
	for _, code := range b {
		seen[code]--
		if seen[code] < 0 {
			return false
		}
	}
	return true
}

func evidenceBySource(r *FindingResult, sourceID string) *Evidence {
	if r == nil {
		return nil
	}
	for _, ev := range r.Evidence {
		if ev.DocumentSourceID == sourceID {
			return ev
		}
	}
	return nil
}

func parseTestTime(c *taskcheck.C, value string) time.Time {
	t, err := time.Parse(time.RFC3339, value)
	c.Check(err == nil, "test fixture time %q must parse: %v", value, err)
	return t
}

// checkWorld asserts every required scenario's production-visible behaviour for
// one decoded format run.
func checkWorld(c *taskcheck.C, rep *Report, tag string) {
	// 1. Positive: different reference strings, same SHA-256 -> waived.
	r := resultByID(c, rep, "CVE-2026-0101")
	checkStatus(c, tag, r, StatusWaived)
	checkReasons(c, tag, r)
	c.Check(r != nil && len(r.Evidence) == 1, "[%s] positive must retain one evidence", tag)
	if ev := evidenceBySource(r, "vendor-a"); ev != nil {
		c.Check(ev.ArtifactMatched && ev.WaiverEligible, "[%s] positive evidence must match artifact and be eligible", tag)
		c.Check(ev.SHA256 == dWidget, "[%s] positive digest = %s, got %s", tag, dWidget, ev.SHA256)
		c.Check(ev.AffectRef == "vex-widget-ref" && ev.ResolvedRef == "vex-widget-ref", "[%s] positive VEX ref resolved in VEX doc", tag)
		c.Check(len(ev.ComponentNamePath) == 1 && ev.ComponentNamePath[0] == "widget-vex", "[%s] positive component path=%v", tag, ev.ComponentNamePath)
		c.Check(ev.SourceAllowed && ev.InWindow && ev.Stance == StanceNotAffected, "[%s] positive trust/time/stance", tag)
		c.Check(ev.Justification == "code_not_present", "[%s] justification copied", tag)
		c.Check(strings.Contains(ev.Location, "vex/positive.json") && strings.Contains(ev.Location, "analysis"), "[%s] evidence location written: %s", tag, ev.Location)
		c.Check(ev.LastUpdatedParsed && ev.LastUpdated.Equal(parseTestTime(c, validAt)), "[%s] lastUpdated written and parsed", tag)
	}

	// 2/3. Inclusive window endpoints.
	rLow := resultByID(c, rep, "CVE-2026-0102")
	checkStatus(c, tag, rLow, StatusWaived)
	if ev := evidenceBySource(rLow, "vendor-a"); ev != nil {
		c.Check(ev.InWindow && ev.LastUpdated.Equal(windowLow), "[%s] lower endpoint %s inclusive (got %s)", tag, windowLow, ev.LastUpdated)
	}
	rHigh := resultByID(c, rep, "GHSA-2026-BOUNDHIGH")
	checkStatus(c, tag, rHigh, StatusWaived)
	if ev := evidenceBySource(rHigh, "vendor-a"); ev != nil {
		c.Check(ev.InWindow && ev.LastUpdated.Equal(auditTime), "[%s] upper endpoint %s inclusive (got %s)", tag, auditTime, ev.LastUpdated)
		c.Check(ev.AdvisoryNamespace == "GHSA", "[%s] namespace from self-filled Source.Name", tag)
	}

	// 4. Same reference string across documents but different digests -> open.
	rSame := resultByID(c, rep, "CVE-2026-0202")
	checkStatus(c, tag, rSame, StatusOpen)
	checkReasons(c, tag, rSame, ReasonDigestMismatch)
	if rSame != nil && rSame.Inventory != nil {
		c.Check(rSame.Inventory.Ref == "shared-ref" && rSame.Inventory.SHA256 == dSharedInv, "[%s] inventory shared-ref digest", tag)
	}
	if ev := evidenceBySource(rSame, "vendor-a"); ev != nil {
		c.Check(ev.AffectRef == "shared-ref", "[%s] the trap uses the same ref string in both docs", tag)
		c.Check(rSame != nil && rSame.Inventory != nil && rSame.Inventory.Ref == ev.AffectRef, "[%s] cross-document ref strings ARE equal here", tag)
		c.Check(ev.SHA256 == dSharedVex && ev.SHA256 != dSharedInv, "[%s] but declared digests differ", tag)
		c.Check(!ev.ArtifactMatched && !ev.WaiverEligible, "[%s] digest mismatch must block waiver", tag)
		c.Check(ev.SourceAllowed && ev.InWindow && ev.State == "not_affected" && ev.Justification != "", "[%s] only the artifact link fails", tag)
	}

	// 5. Nested component with same name as a root decoy -> waived via recursion.
	rNested := resultByID(c, rep, "GHSA-2026-NESTED")
	checkStatus(c, tag, rNested, StatusWaived)
	if rNested != nil && rNested.Inventory != nil {
		c.Check(strings.Join(rNested.Inventory.NamePath, "/") == "acme-app/middle-service/lib",
			"[%s] inventory nested name path=%v", tag, rNested.Inventory.NamePath)
		c.Check(fmt.Sprint(rNested.Inventory.IndexPath) == "[2 0 0]", "[%s] inventory nested index path=%v", tag, rNested.Inventory.IndexPath)
		c.Check(rNested.Inventory.SHA256 == dNested, "[%s] nested inventory digest", tag)
	}
	if ev := evidenceBySource(rNested, "vendor-a"); ev != nil {
		c.Check(strings.Join(ev.ComponentNamePath, "/") == "vendor-app/lib", "[%s] VEX nested name path=%v", tag, ev.ComponentNamePath)
		c.Check(fmt.Sprint(ev.ComponentIndexPath) == "[0 0]", "[%s] VEX nested index path=%v", tag, ev.ComponentIndexPath)
		c.Check(ev.SHA256 == dNested && ev.ArtifactMatched, "[%s] nested same-name entities confirmed by digest", tag)
	}

	// 6. Two-level nesting.
	rDeep := resultByID(c, rep, "CVE-2026-0303")
	checkStatus(c, tag, rDeep, StatusWaived)
	if ev := evidenceBySource(rDeep, "vendor-a"); ev != nil {
		c.Check(strings.Join(ev.ComponentNamePath, "/") == "vendor-app-2/middle/lib", "[%s] deep path=%v", tag, ev.ComponentNamePath)
		c.Check(ev.SHA256 == dDeep && ev.ArtifactMatched, "[%s] deep nested digest match", tag)
	}

	// 7. Duplicate bom-ref in the inventory -> distinguishable manual review.
	rDupInv := resultByID(c, rep, "CVE-2026-0404")
	checkStatus(c, tag, rDupInv, StatusManualReview)
	checkReasons(c, tag, rDupInv, ReasonDuplicateReference)
	if rDupInv != nil && rDupInv.Inventory != nil {
		c.Check(rDupInv.Inventory.Candidates == 2 && rDupInv.Inventory.Reason == ReasonDuplicateReference,
			"[%s] inventory duplicate candidates=%d", tag, rDupInv.Inventory.Candidates)
	}

	// 8. Duplicate bom-ref inside the VEX document -> manual review.
	rDupVex := resultByID(c, rep, "CVE-2026-0405")
	checkStatus(c, tag, rDupVex, StatusManualReview)
	checkReasons(c, tag, rDupVex, ReasonDuplicateReference)
	if rDupVex != nil && rDupVex.Inventory != nil {
		c.Check(rDupVex.Inventory.SHA256 == dVexDupTarget, "[%s] inventory side of VEX-dup scenario is clean", tag)
	}
	if ev := evidenceBySource(rDupVex, "vendor-a"); ev != nil {
		c.Check(ev.ManualReason == ReasonDuplicateReference && ev.Candidates == 2,
			"[%s] VEX duplicate evidence flagged candidates=%d", tag, ev.Candidates)
	}

	// 9. Same entity declares two distinct SHA-256 -> manual.
	rConflictHash := resultByID(c, rep, "CVE-2026-0406")
	checkStatus(c, tag, rConflictHash, StatusManualReview)
	checkReasons(c, tag, rConflictHash, ReasonConflictingDigests)
	if rConflictHash != nil && rConflictHash.Inventory != nil {
		c.Check(rConflictHash.Inventory.Reason == ReasonConflictingDigests && rConflictHash.Inventory.SHA256 == "",
			"[%s] conflicting digests must not yield a usable digest", tag)
	}

	// 10/11. Missing SHA-256 (none at all / MD5 only) -> manual missing_digest.
	rMissing := resultByID(c, rep, "CVE-2026-0407")
	checkStatus(c, tag, rMissing, StatusManualReview)
	checkReasons(c, tag, rMissing, ReasonMissingDigest)
	rMD5 := resultByID(c, rep, "CVE-2026-0408")
	checkStatus(c, tag, rMD5, StatusManualReview)
	checkReasons(c, tag, rMD5, ReasonMissingDigest)

	// 12. Malformed SHA-256 -> a distinct invalid_digest manual code.
	rInvalid := resultByID(c, rep, "CVE-2026-0409")
	checkStatus(c, tag, rInvalid, StatusManualReview)
	checkReasons(c, tag, rInvalid, ReasonInvalidDigest)
	c.Check(rInvalid != nil && !rInvalid.HasReason(ReasonMissingDigest), "[%s] invalid digest must be distinguishable from missing", tag)

	// 13. Finding reference absent from inventory -> manual unresolved.
	rGhost := resultByID(c, rep, "CVE-2026-0410")
	checkStatus(c, tag, rGhost, StatusManualReview)
	checkReasons(c, tag, rGhost, ReasonFindingComponentUnresolved)

	// 14. Perfect waiver document bound to an unauthorized host source.
	rUnauth := resultByID(c, rep, "CVE-2026-0505")
	checkStatus(c, tag, rUnauth, StatusOpen)
	checkReasons(c, tag, rUnauth, ReasonSourceNotAllowed)
	if ev := evidenceBySource(rUnauth, "untrusted-supplier"); ev != nil {
		c.Check(!ev.SourceAllowed && ev.DocumentSourceID == "untrusted-supplier", "[%s] bound source recorded and unallowed", tag)
		c.Check(ev.ArtifactMatched && ev.InWindow && ev.State == "not_affected" && ev.Justification != "",
			"[%s] document content is valid; only host authorization fails", tag)
		c.Check(!ev.WaiverEligible, "[%s] unauthorized source must not produce a waiver", tag)
		c.Check(strings.Contains(ev.Location, "vex/unauthorized-source.json"), "[%s] source evidence location", tag)
	}

	// 15. Self-filled Vulnerability.Source impersonates an allowed source id.
	rImp := resultByID(c, rep, "VA-2026-0001")
	checkStatus(c, tag, rImp, StatusOpen)
	checkReasons(c, tag, rImp, ReasonSourceNotAllowed)
	if ev := evidenceBySource(rImp, "rogue-feed"); ev != nil {
		c.Check(ev.AdvisoryNamespace == "vendor-a", "[%s] self-filled Source.Name used for namespace identity only", tag)
		c.Check(strings.Contains(ev.SelfReportedSourceURL, "vendor-a.example"), "[%s] self-reported URL recorded", tag)
		c.Check(!ev.SourceAllowed && ev.DocumentSourceID == "rogue-feed", "[%s] trust follows host binding rogue-feed, not self-source", tag)
		c.Check(ev.ArtifactMatched && !ev.WaiverEligible, "[%s] impersonation must not waive", tag)
	}

	// 16. Expired window (timeout).
	rExpired := resultByID(c, rep, "CVE-2026-0606")
	checkStatus(c, tag, rExpired, StatusOpen)
	checkReasons(c, tag, rExpired, ReasonExpiredLastUpdated)
	if ev := evidenceBySource(rExpired, "vendor-a"); ev != nil {
		c.Check(ev.LastUpdatedParsed && !ev.InWindow && ev.LastUpdated.Equal(parseTestTime(c, expiredAt)), "[%s] expired time classified", tag)
	}

	// 17. Future date.
	rFuture := resultByID(c, rep, "CVE-2026-0707")
	checkStatus(c, tag, rFuture, StatusOpen)
	checkReasons(c, tag, rFuture, ReasonFutureLastUpdated)
	if ev := evidenceBySource(rFuture, "vendor-a"); ev != nil {
		c.Check(ev.LastUpdatedParsed && ev.LastUpdated.After(auditTime) && !ev.InWindow, "[%s] future time classified", tag)
	}

	// 18/19. Missing / unparseable time.
	rNoTime := resultByID(c, rep, "CVE-2026-0808")
	checkStatus(c, tag, rNoTime, StatusOpen)
	checkReasons(c, tag, rNoTime, ReasonMissingLastUpdated)
	if ev := evidenceBySource(rNoTime, "vendor-a"); ev != nil {
		c.Check(!ev.LastUpdatedParsed && ev.LastUpdatedRaw == "", "[%s] missing time recorded empty", tag)
	}
	rBadTime := resultByID(c, rep, "CVE-2026-0909")
	checkStatus(c, tag, rBadTime, StatusOpen)
	checkReasons(c, tag, rBadTime, ReasonUnparseableLastUpdated)
	if ev := evidenceBySource(rBadTime, "vendor-a"); ev != nil {
		c.Check(!ev.LastUpdatedParsed && ev.LastUpdatedRaw == badTimeAt, "[%s] unparseable raw time retained", tag)
	}

	// 20. Missing justification.
	rNoJust := resultByID(c, rep, "CVE-2026-1010")
	checkStatus(c, tag, rNoJust, StatusOpen)
	checkReasons(c, tag, rNoJust, ReasonMissingJustification)
	if ev := evidenceBySource(rNoJust, "vendor-a"); ev != nil {
		c.Check(ev.State == "not_affected" && ev.InWindow && ev.Justification == "" && !ev.WaiverEligible, "[%s] justification required", tag)
	}

	// 21. Explicit non-not_affected state (false_positive is not enough).
	rWrong := resultByID(c, rep, "CVE-2026-1111")
	checkStatus(c, tag, rWrong, StatusOpen)
	checkReasons(c, tag, rWrong, ReasonStateNotNotAffected)
	if ev := evidenceBySource(rWrong, "vendor-a"); ev != nil {
		c.Check(ev.State == "false_positive" && ev.Stance == StanceOther, "[%s] only exact not_affected waives", tag)
	}

	// 22. Trusted conflict: one waivable, one explicitly affected, same window.
	rConflict := resultByID(c, rep, "CVE-2026-1212")
	checkStatus(c, tag, rConflict, StatusOpen)
	c.Check(rConflict != nil && rConflict.Conflict, "[%s] conflict must be explicitly flagged", tag)
	checkReasons(c, tag, rConflict, ReasonEvidenceConflict)
	if rConflict != nil {
		c.Check(len(rConflict.Evidence) == 2, "[%s] conflict must retain both evidence records, got %d", tag, len(rConflict.Evidence))
		waiverEv := evidenceBySource(rConflict, "vendor-a")
		affectedEv := evidenceBySource(rConflict, "vendor-b")
		c.Check(waiverEv != nil && waiverEv.WaiverEligible && waiverEv.Stance == StanceNotAffected && waiverEv.InWindow, "[%s] conflict waiver side", tag)
		c.Check(affectedEv != nil && affectedEv.SourceAllowed && affectedEv.InWindow && affectedEv.Stance == StanceAffected, "[%s] conflict affected side", tag)
		c.Check(waiverEv != nil && affectedEv != nil && waiverEv.SHA256 == dConflictArt && affectedEv.SHA256 == dConflictArt, "[%s] both conflict sides same artifact digest", tag)
		c.Check(strings.Contains(waiverEv.Location, "vex/conflict-waiver.json"), "[%s] waiver evidence location", tag)
		c.Check(strings.Contains(affectedEv.Location, "vex/conflict-affected.xml"), "[%s] affected evidence location", tag)
		c.Check(strings.Contains(strings.Join(rConflict.Messages, "\n"), string(ReasonEvidenceConflict)), "[%s] conflict label written to messages", tag)
	}

	// 23. No advisory identity match at all.
	rOrphan := resultByID(c, rep, "CVE-2026-9999")
	checkStatus(c, tag, rOrphan, StatusOpen)
	checkReasons(c, tag, rOrphan, ReasonNoAdvisoryMatch)
	c.Check(rOrphan != nil && len(rOrphan.Evidence) == 0, "[%s] orphan has no evidence", tag)

	// 24. Identity matches but the VEX affect ref is absent from its document.
	rVexMiss := resultByID(c, rep, "CVE-2026-1313")
	checkStatus(c, tag, rVexMiss, StatusOpen)
	checkReasons(c, tag, rVexMiss, ReasonVEXReferenceUnresolved)
	if ev := evidenceBySource(rVexMiss, "vendor-a"); ev != nil {
		c.Check(ev.Resolution == "not_found" && !ev.ArtifactMatched, "[%s] unresolved VEX ref", tag)
		c.Check(containsReason(ev.Problems, ReasonVEXReferenceUnresolved), "[%s] problem recorded on evidence", tag)
	}
}

func containsReason(codes []Reason, want Reason) bool {
	for _, code := range codes {
		if code == want {
			return true
		}
	}
	return false
}

// checkReversal re-runs the entire corpus with fully reversed findings and
// document order and compares the canonical per-finding judgment.
func checkReversal(c *taskcheck.C, corp *corpus, forward *Report, inv *cdx.BOM, docs []Document, tag string) {
	revFindings := make([]Finding, len(corp.findings))
	for i := range corp.findings {
		revFindings[len(corp.findings)-1-i] = corp.findings[i]
	}
	revDocs := make([]Document, len(docs))
	for i := range docs {
		revDocs[len(docs)-1-i] = docs[i]
	}

	reversed, err := Audit(Config{
		Inventory:      inv,
		Findings:       revFindings,
		Documents:      revDocs,
		AllowedSources: corp.allowed,
		AuditTime:      auditTime,
		Validity:       validity,
	})
	c.Check(err == nil, "[%s] reversed-order Audit error: %v", tag, err)
	if reversed == nil {
		return
	}

	fwd := make(map[string]string, len(forward.Results))
	for _, r := range forward.Results {
		fwd[findingKey(r.Finding)] = canonicalResult(r)
	}
	rev := make(map[string]string, len(reversed.Results))
	for _, r := range reversed.Results {
		rev[findingKey(r.Finding)] = canonicalResult(r)
	}
	c.Check(len(fwd) == len(rev), "[%s] reversal result count", tag)
	for key, wantCanonical := range fwd {
		gotCanonical := rev[key]
		c.Check(gotCanonical == wantCanonical,
			"[%s] judgment must be order-independent for %s\n--- forward ---\n%s\n--- reversed ---\n%s",
			tag, key, wantCanonical, gotCanonical)
	}

	// The conflict judgment in particular must not flip with document order.
	conflict := reversed.Find("CVE", "CVE-2026-1212", "conflict-artifact-ref")
	c.Check(conflict != nil && conflict.Status == StatusOpen && conflict.Conflict && len(conflict.Evidence) == 2,
		"[%s] reversed input still yields evidence conflict with both records", tag)
}

func findingKey(f Finding) string {
	return f.Namespace + "\x00" + f.AdvisoryID + "\x00" + f.ComponentRef
}

func canonicalResult(r *FindingResult) string {
	var b strings.Builder
	fmt.Fprintf(&b, "KEY=%s\nSTATUS=%s CONFLICT=%t REASONS=%s\n",
		findingKey(r.Finding), r.Status, r.Conflict, strings.Join(reasonStrings(canonicalReasons(r.Reasons)), ","))
	evs := append([]*Evidence(nil), r.Evidence...)
	sort.Slice(evs, func(i, j int) bool { return canonicalEvidence(evs[i]) < canonicalEvidence(evs[j]) })
	for _, ev := range evs {
		b.WriteString("EV " + canonicalEvidence(ev) + "\n")
	}
	return b.String()
}

func canonicalEvidence(e *Evidence) string {
	if e == nil {
		return "<nil>"
	}
	paths := make([]string, 0, len(e.ComponentIndexPath))
	for _, p := range e.ComponentIndexPath {
		paths = append(paths, fmt.Sprintf("%d", p))
	}
	return strings.Join([]string{
		e.DocumentSourceID,
		fmt.Sprintf("allowed=%t", e.SourceAllowed),
		"ns=" + e.AdvisoryNamespace,
		"id=" + e.VulnerabilityID,
		"affect=" + e.AffectRef,
		"resolved=" + e.ResolvedRef,
		"namePath=" + strings.Join(e.ComponentNamePath, "/"),
		"indexPath=" + strings.Join(paths, ","),
		"sha=" + e.SHA256,
		"resolution=" + e.Resolution,
		"manual=" + string(e.ManualReason),
		"stance=" + string(e.Stance),
		"state=" + e.State,
		"just=" + e.Justification,
		"rawUpdated=" + e.LastUpdatedRaw,
		fmt.Sprintf("parsed=%t", e.LastUpdatedParsed),
		"updated=" + e.LastUpdated.Format(time.RFC3339Nano),
		fmt.Sprintf("window=%t", e.InWindow),
		fmt.Sprintf("matched=%t", e.ArtifactMatched),
		fmt.Sprintf("eligible=%t", e.WaiverEligible),
		"problems=" + strings.Join(reasonStrings(canonicalReasons(e.Problems)), ","),
		"candidates=" + fmt.Sprintf("%d", e.Candidates),
		"loc=" + e.Location,
	}, "|")
}

// runRawManifestChecks decodes hand-written JSON and XML manifest text directly
// through the library readers and exercises the same-reference/different-digest
// trap in each syntax plus a literal JSON positive.
func runRawManifestChecks(c *taskcheck.C) {
	rawInvJSON := digestSeed("raw-json-inventory")
	rawVexJSON := digestSeed("raw-json-vex-different")
	rawPosDigest := digestSeed("raw-json-positive-same")

	jsonInventory := fmt.Sprintf(`{
  "bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
  "components": [
    {"type": "library", "name": "raw-shared", "bom-ref": "raw-shared-ref",
     "hashes": [{"alg": "SHA-256", "content": %q}]}
  ]
}`, rawInvJSON)
	jsonVEX := fmt.Sprintf(`{
  "bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
  "components": [
    {"type": "library", "name": "raw-shared-vex", "bom-ref": "raw-shared-ref",
     "hashes": [{"alg": "SHA-256", "content": %q}]}
  ],
  "vulnerabilities": [
    {"id": "CVE-2026-7777",
     "source": {"name": "CVE", "url": "https://advisories.example/CVE-2026-7777"},
     "analysis": {"state": "not_affected", "justification": "code_not_present", "lastUpdated": "2026-11-20T08:30:00Z"},
     "affects": [{"ref": "raw-shared-ref"}]}
  ]
}`, rawVexJSON)

	invJ := decodeRaw(c, jsonInventory, cdx.BOMFileFormatJSON)
	vexJ := decodeRaw(c, jsonVEX, cdx.BOMFileFormatJSON)
	repJ, err := Audit(Config{
		Inventory:      invJ,
		Findings:       []Finding{{Namespace: "CVE", AdvisoryID: "CVE-2026-7777", ComponentRef: "raw-shared-ref"}},
		Documents:      []Document{{SourceID: "vendor-a", Location: "raw-json-vex.json", BOM: vexJ}},
		AllowedSources: []string{"vendor-a"}, AuditTime: auditTime, Validity: validity,
	})
	c.Check(err == nil, "raw JSON audit error: %v", err)
	rj := repJ.Find("CVE", "CVE-2026-7777", "raw-shared-ref")
	checkStatus(c, "raw-json", rj, StatusOpen)
	checkReasons(c, "raw-json", rj, ReasonDigestMismatch)
	if ev := evidenceBySource(rj, "vendor-a"); ev != nil {
		c.Check(ev.SHA256 == rawVexJSON && ev.AffectRef == "raw-shared-ref", "raw JSON VEX digest/ref")
	}
	if rj != nil && rj.Inventory != nil {
		c.Check(rj.Inventory.SHA256 == rawInvJSON, "raw JSON inventory digest")
	}

	// Literal JSON positive with different refs and one shared digest.
	jsonPosInv := fmt.Sprintf(`{
  "bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
  "components": [{"type": "library", "name": "raw-pos-inv", "bom-ref": "raw-pos-inv-ref",
    "hashes": [{"alg": "SHA-256", "content": %q}]}]
}`, rawPosDigest)
	jsonPosVex := fmt.Sprintf(`{
  "bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
  "components": [{"type": "library", "name": "raw-pos-vex", "bom-ref": "raw-pos-vex-ref",
    "hashes": [{"alg": "SHA-256", "content": %q}]}],
  "vulnerabilities": [
    {"id": "CVE-2026-7778", "source": {"name": "CVE"},
     "analysis": {"state": "not_affected", "justification": "code_not_present", "lastUpdated": "2026-11-20T08:30:00Z"},
     "affects": [{"ref": "raw-pos-vex-ref"}]}
  ]
}`, rawPosDigest)
	repPos, err := Audit(Config{
		Inventory:      decodeRaw(c, jsonPosInv, cdx.BOMFileFormatJSON),
		Findings:       []Finding{{Namespace: "CVE", AdvisoryID: "CVE-2026-7778", ComponentRef: "raw-pos-inv-ref"}},
		Documents:      []Document{{SourceID: "vendor-a", Location: "raw-json-positive.json", BOM: decodeRaw(c, jsonPosVex, cdx.BOMFileFormatJSON)}},
		AllowedSources: []string{"vendor-a"}, AuditTime: auditTime, Validity: validity,
	})
	c.Check(err == nil, "raw JSON positive audit error: %v", err)
	rp := repPos.Find("CVE", "CVE-2026-7778", "raw-pos-inv-ref")
	checkStatus(c, "raw-json-positive", rp, StatusWaived)

	// Hand-written XML twin of the same-reference/different-digest trap.
	rawInvXML := digestSeed("raw-xml-inventory")
	rawVexXML := digestSeed("raw-xml-vex-different")
	xmlInventory := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<bom xmlns="http://cyclonedx.org/schema/bom/1.6" version="1">
  <components>
    <component type="library" bom-ref="raw-xml-shared-ref">
      <name>raw-xml-shared</name>
      <hashes><hash alg="SHA-256">%s</hash></hashes>
    </component>
  </components>
</bom>`, rawInvXML)
	xmlVEX := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<bom xmlns="http://cyclonedx.org/schema/bom/1.6" version="1">
  <components>
    <component type="library" bom-ref="raw-xml-shared-ref">
      <name>raw-xml-shared-vex</name>
      <hashes><hash alg="SHA-256">%s</hash></hashes>
    </component>
  </components>
  <vulnerabilities>
    <vulnerability>
      <id>CVE-2026-8888</id>
      <source><name>CVE</name></source>
      <analysis>
        <state>not_affected</state>
        <justification>code_not_present</justification>
        <lastUpdated>2026-11-20T08:30:00Z</lastUpdated>
      </analysis>
      <affects><target><ref>raw-xml-shared-ref</ref></target></affects>
    </vulnerability>
  </vulnerabilities>
</bom>`, rawVexXML)

	invX := decodeRaw(c, xmlInventory, cdx.BOMFileFormatXML)
	vexX := decodeRaw(c, xmlVEX, cdx.BOMFileFormatXML)
	repX, err := Audit(Config{
		Inventory:      invX,
		Findings:       []Finding{{Namespace: "CVE", AdvisoryID: "CVE-2026-8888", ComponentRef: "raw-xml-shared-ref"}},
		Documents:      []Document{{SourceID: "vendor-a", Location: "raw-xml-vex.xml", BOM: vexX}},
		AllowedSources: []string{"vendor-a"}, AuditTime: auditTime, Validity: validity,
	})
	c.Check(err == nil, "raw XML audit error: %v", err)
	rx := repX.Find("CVE", "CVE-2026-8888", "raw-xml-shared-ref")
	checkStatus(c, "raw-xml", rx, StatusOpen)
	checkReasons(c, "raw-xml", rx, ReasonDigestMismatch)
	if ev := evidenceBySource(rx, "vendor-a"); ev != nil {
		c.Check(ev.SHA256 == rawVexXML && ev.AffectRef == "raw-xml-shared-ref", "raw XML VEX digest/ref decoded")
		c.Check(strings.Contains(ev.Location, "raw-xml-vex.xml"), "raw XML evidence location")
	}
	if rx != nil && rx.Inventory != nil {
		c.Check(rx.Inventory.SHA256 == rawInvXML && rx.Inventory.Resolution == string(digestOK), "raw XML inventory digest decoded")
	}
}

// runSourceSwitchChecks reuses one decoded perfect VEX BOM under different host
// bindings and allowlists to prove the host-bound source is the trust authority.
func runSourceSwitchChecks(c *taskcheck.C) {
	posDigest := digestSeed("switch-same-artifact")
	invText := fmt.Sprintf(`{
  "bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
  "components": [{"type": "library", "name": "switch-lib", "bom-ref": "switch-inv-ref",
    "hashes": [{"alg": "SHA-256", "content": %q}]}]
}`, posDigest)
	vexText := fmt.Sprintf(`{
  "bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
  "components": [{"type": "library", "name": "switch-lib-vex", "bom-ref": "switch-vex-ref",
    "hashes": [{"alg": "SHA-256", "content": %q}]}],
  "vulnerabilities": [
    {"id": "CVE-2026-SWITCH", "source": {"name": "CVE"},
     "analysis": {"state": "not_affected", "justification": "code_not_present", "lastUpdated": "2026-11-20T08:30:00Z"},
     "affects": [{"ref": "switch-vex-ref"}]}
  ]
}`, posDigest)
	inv := decodeRaw(c, invText, cdx.BOMFileFormatJSON)
	vex := decodeRaw(c, vexText, cdx.BOMFileFormatJSON)
	f := Finding{Namespace: "CVE", AdvisoryID: "CVE-2026-SWITCH", ComponentRef: "switch-inv-ref"}

	auditWith := func(sourceID string, allowed []string) *FindingResult {
		rep, err := Audit(Config{
			Inventory: inv, Findings: []Finding{f},
			Documents:      []Document{{SourceID: sourceID, Location: "switch-vex.json", BOM: vex}},
			AllowedSources: allowed, AuditTime: auditTime, Validity: validity,
		})
		c.Check(err == nil, "switch audit error: %v", err)
		return rep.Find(f.Namespace, f.AdvisoryID, f.ComponentRef)
	}

	rTrusted := auditWith("vendor-a", []string{"vendor-a"})
	checkStatus(c, "switch-trusted", rTrusted, StatusWaived)

	rUnknown := auditWith("host-unknown", []string{"vendor-a"})
	checkStatus(c, "switch-unauthorized-binding", rUnknown, StatusOpen)
	checkReasons(c, "switch-unauthorized-binding", rUnknown, ReasonSourceNotAllowed)

	// The host may explicitly allow the newly bound source; the same document
	// content then waives — the decision tracks the binding, not the bytes.
	rAllowed := auditWith("host-unknown", []string{"host-unknown"})
	checkStatus(c, "switch-explicitly-allowed-binding", rAllowed, StatusWaived)
}

// runReadOnlyCheck verifies Audit never mutates the decoded BOMs it is given.
func runReadOnlyCheck(c *taskcheck.C) {
	text := `{
  "bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
  "components": [{"type": "library", "name": "readonly-lib", "bom-ref": "readonly-ref",
    "hashes": [{"alg": "SHA-256", "content": "` + digestSeed("readonly") + `"}]}],
  "vulnerabilities": [
    {"id": "CVE-2026-READONLY", "source": {"name": "CVE"},
     "analysis": {"state": "not_affected", "justification": "code_not_present", "lastUpdated": "2026-11-20T08:30:00Z"},
     "affects": [{"ref": "readonly-ref"}]}
  ]
}`
	bom := decodeRaw(c, text, cdx.BOMFileFormatJSON)
	c.Check(bom != nil && bom.Components != nil && len(*bom.Components) == 1, "readonly fixture component count")
	c.Check(bom.Vulnerabilities != nil && len(*bom.Vulnerabilities) == 1, "readonly fixture vuln count")
	beforeRef := (*bom.Components)[0].BOMRef
	beforeHash := (*(*bom.Components)[0].Hashes)[0].Value
	beforeUpdated := (*bom.Vulnerabilities)[0].Analysis.LastUpdated

	_, err := Audit(Config{
		Inventory:      bom,
		Findings:       []Finding{{Namespace: "CVE", AdvisoryID: "CVE-2026-READONLY", ComponentRef: "readonly-ref"}},
		Documents:      []Document{{SourceID: "vendor-a", BOM: bom}}, // same BOM as both sides: read-only use
		AllowedSources: []string{"vendor-a"}, AuditTime: auditTime, Validity: validity,
	})
	c.Check(err == nil, "readonly audit error: %v", err)

	c.Check((*bom.Components)[0].BOMRef == beforeRef, "inventory BOM bom-ref not rewritten")
	c.Check((*(*bom.Components)[0].Hashes)[0].Value == beforeHash, "inventory BOM hash not rewritten")
	c.Check((*bom.Vulnerabilities)[0].Analysis.LastUpdated == beforeUpdated, "VEX BOM lastUpdated not rewritten")
	c.Check(len(*bom.Components) == 1 && len(*bom.Vulnerabilities) == 1, "BOM slices not mutated")
}
