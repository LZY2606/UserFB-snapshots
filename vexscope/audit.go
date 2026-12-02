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

// Package vexscope is a read-only audit layer that decides whether the VEX
// statements attached to a release provide sufficient evidence to close the
// local findings of that release.
//
// The audit never rewrites the inventory BOM or any VEX document, never
// verifies signatures and never queries network advisories. It consumes BOMs
// already decoded with the library's JSON/XML readers (cdx.NewBOMDecoder) and
// works entirely from the declared references, component digests and analysis
// metadata.
//
// Trust model: the host binds an independently confirmed source identifier to
// every VEX document (Document.SourceID). Only that binding, checked against
// Config.AllowedSources, can authorize a VEX statement. The Vulnerability.Source
// value self-reported inside a VEX document is used solely to identify the
// advisory namespace; it never grants trust.
//
// Artifact identity: a bom-ref is only resolved inside the document that
// contains it. References from the local finding (inventory BOM) and from VEX
// affects are never compared as strings across documents. Entities are paired
// only after each side has been resolved in its own document and the two
// entities declare the same complete, valid SHA-256 digest.
package vexscope

import (
	"errors"
	"fmt"
	"sort"
	"strings"
	"time"

	cdx "github.com/CycloneDX/cyclonedx-go"
)

// Status is the audited disposition of one local finding.
type Status string

const (
	// StatusWaived means a same-identity, same-artifact, trusted, in-window
	// not_affected statement with justification exists.
	StatusWaived Status = "waived"
	// StatusOpen means the finding stays open because no sufficient waiver
	// evidence exists, or because trusted evidence conflicts.
	StatusOpen Status = "open"
	// StatusManualReview means reference/digest data is ambiguous or defective
	// and a human must inspect the documents.
	StatusManualReview Status = "manual_review"
)

// Reason is a stable, machine-readable code describing why a finding was not
// waived or why manual review is required.
type Reason string

const (
	// ReasonFindingComponentUnresolved: the finding's component reference does
	// not resolve to any component in the inventory BOM.
	ReasonFindingComponentUnresolved Reason = "finding_component_unresolved"
	// ReasonDuplicateReference: one bom-ref resolves to several components in a
	// document (引用重名).
	ReasonDuplicateReference Reason = "duplicate_reference"
	// ReasonConflictingDigests: one entity declares several distinct valid
	// SHA-256 digests (同实体声明多个不同 SHA-256).
	ReasonConflictingDigests Reason = "conflicting_sha256"
	// ReasonMissingDigest: the resolved entity declares no complete SHA-256
	// digest (缺少摘要).
	ReasonMissingDigest Reason = "missing_sha256"
	// ReasonInvalidDigest: a SHA-256 value is present but is not a complete,
	// valid 64-hex digest.
	ReasonInvalidDigest Reason = "invalid_sha256"
	// ReasonNoAdvisoryMatch: no VEX vulnerability carries the same advisory
	// namespace and identifier as the finding.
	ReasonNoAdvisoryMatch Reason = "no_advisory_match"
	// ReasonVEXReferenceUnresolved: a VEX affect reference does not resolve to
	// any component inside that VEX document.
	ReasonVEXReferenceUnresolved Reason = "vex_reference_unresolved"
	// ReasonDigestMismatch: both references resolved, but the entities'
	// SHA-256 digests differ, so they are not the same artifact.
	ReasonDigestMismatch Reason = "digest_mismatch"
	// ReasonSourceNotAllowed: the host-bound source of a VEX document is not in
	// the allowed source set. Self-reported in-document sources are irrelevant.
	ReasonSourceNotAllowed Reason = "source_not_allowed"
	// ReasonStateNotNotAffected: the VEX analysis state is not explicitly
	// "not_affected".
	ReasonStateNotNotAffected Reason = "state_not_not_affected"
	// ReasonMissingJustification: the not_affected statement has no justification.
	ReasonMissingJustification Reason = "missing_justification"
	// ReasonMissingLastUpdated: analysis.lastUpdated is absent.
	ReasonMissingLastUpdated Reason = "missing_last_updated"
	// ReasonUnparseableLastUpdated: analysis.lastUpdated cannot be parsed.
	ReasonUnparseableLastUpdated Reason = "unparseable_last_updated"
	// ReasonFutureLastUpdated: analysis.lastUpdated is after the fixed audit time.
	ReasonFutureLastUpdated Reason = "future_last_updated"
	// ReasonExpiredLastUpdated: analysis.lastUpdated is before
	// auditTime-validityWindow (the waiver is stale / 超时).
	ReasonExpiredLastUpdated Reason = "last_updated_outside_window"
	// ReasonEvidenceConflict: two trusted, in-window statements for the same
	// advisory and artifact disagree (one explicitly affected, one waivable).
	// The finding remains open and both pieces of evidence are retained.
	ReasonEvidenceConflict Reason = "evidence_conflict"
)

// Stance classifies the position a VEX statement takes on the finding.
type Stance string

const (
	StanceUnknown     Stance = "unknown"
	StanceNotAffected Stance = "not_affected"
	StanceAffected    Stance = "affected"
	StanceOther       Stance = "other"
)

// Finding is one local discovered issue: an advisory namespace, the advisory
// identifier within that namespace and the component reference as written in
// the inventory BOM.
type Finding struct {
	Namespace    string
	AdvisoryID   string
	ComponentRef string
}

// Document is one VEX CycloneDX BOM together with the source identifier the
// host has independently confirmed for that document. The SourceID binding is
// the only authorization signal; the BOM's own Vulnerability.Source values are
// self-reported and used for namespace identification only.
type Document struct {
	// SourceID is the host-confirmed source identifier bound to this document.
	SourceID string
	// Location is an optional evidence locator supplied by the host (file name
	// or URI). It is copied into evidence locations.
	Location string
	// BOM is the VEX document already decoded through the library JSON/XML
	// reader. The audit does not modify it.
	BOM *cdx.BOM
}

// Config is the audit entry input.
type Config struct {
	// Inventory is the saved release CycloneDX BOM.
	Inventory *cdx.BOM
	// Findings are the local discovered issues to adjudicate.
	Findings []Finding
	// Documents are the supplier VEX documents with host-bound sources.
	Documents []Document
	// AllowedSources is the allowlist of host-confirmed source identifiers that
	// may authorise a waiver.
	AllowedSources []string
	// AuditTime is the fixed audit instant. It must be non-zero; the audit does
	// not read the wall clock.
	AuditTime time.Time
	// Validity is the waiver freshness duration. A lastUpdated value is valid
	// when it falls in the inclusive interval [AuditTime-Validity, AuditTime].
	Validity time.Duration
}

// Report is the read-only audit result.
type Report struct {
	AuditTime      time.Time        `json:"auditTime"`
	WindowStart    time.Time        `json:"windowStart"`
	ValidityWindow time.Duration    `json:"validityWindow"`
	AllowedSources []string         `json:"allowedSources"`
	Results        []*FindingResult `json:"results"`
}

// Find returns the result for the given finding identity, or nil.
func (r *Report) Find(namespace, advisoryID, componentRef string) *FindingResult {
	if r == nil {
		return nil
	}
	for _, res := range r.Results {
		if res != nil &&
			normalizeNamespace(res.Finding.Namespace) == normalizeNamespace(namespace) &&
			strings.TrimSpace(res.Finding.AdvisoryID) == strings.TrimSpace(advisoryID) &&
			strings.TrimSpace(res.Finding.ComponentRef) == strings.TrimSpace(componentRef) {
			return res
		}
	}
	return nil
}

// FindingResult is the adjudication of one Finding.
type FindingResult struct {
	Finding   Finding       `json:"finding"`
	Status    Status        `json:"status"`
	Conflict  bool          `json:"conflict"`
	Reasons   []Reason      `json:"reasons"`
	Messages  []string      `json:"messages,omitempty"`
	Inventory *InventoryRef `json:"inventory,omitempty"`
	Evidence  []*Evidence   `json:"evidence"`
}

// HasReason reports whether the result carries the given reason code.
func (r *FindingResult) HasReason(code Reason) bool {
	if r == nil {
		return false
	}
	for _, got := range r.Reasons {
		if got == code {
			return true
		}
	}
	return false
}

// InventoryRef summarises how the finding's component reference resolved inside
// the inventory BOM.
type InventoryRef struct {
	Ref        string   `json:"ref"`
	NamePath   []string `json:"namePath,omitempty"`
	IndexPath  []int    `json:"indexPath,omitempty"`
	SHA256     string   `json:"sha256,omitempty"`
	Resolution string   `json:"resolution"`
	Reason     Reason   `json:"reason,omitempty"`
	Candidates int      `json:"candidates"`
}

// Evidence is one (VEX document, vulnerability, affect target) statement that
// matched the finding's advisory identity. All fields needed for an audit
// trail are written; nothing here is verified against a signature or network.
type Evidence struct {
	// DocumentSourceID is the host-bound source identifier (trust authority).
	DocumentSourceID string `json:"documentSourceId"`
	// DocumentLocation is the host-supplied document locator, if any.
	DocumentLocation string `json:"documentLocation,omitempty"`
	// SourceAllowed reports whether DocumentSourceID is in the allowlist.
	SourceAllowed bool `json:"sourceAllowed"`

	VulnerabilityBOMRef string `json:"vulnerabilityBomRef,omitempty"`
	VulnerabilityID     string `json:"vulnerabilityId"`
	// AdvisoryNamespace is the namespace as self-reported by the document's
	// Vulnerability.Source.Name. It is used for identity matching only.
	AdvisoryNamespace string `json:"advisoryNamespace,omitempty"`
	// SelfReportedSourceURL is the self-filled Source.URL, recorded but never
	// used for trust.
	SelfReportedSourceURL string `json:"selfReportedSourceUrl,omitempty"`

	AffectRef          string   `json:"affectRef"`
	ResolvedRef        string   `json:"resolvedRef,omitempty"`
	ComponentNamePath  []string `json:"componentNamePath,omitempty"`
	ComponentIndexPath []int    `json:"componentIndexPath,omitempty"`
	SHA256             string   `json:"sha256,omitempty"`
	Resolution         string   `json:"resolution"`
	// ManualReason is set when the referenced entity has a data-quality defect
	// requiring human review.
	ManualReason Reason `json:"manualReason,omitempty"`
	Candidates   int    `json:"candidates,omitempty"`

	Stance        Stance `json:"stance"`
	State         string `json:"state,omitempty"`
	Justification string `json:"justification,omitempty"`

	LastUpdatedRaw    string    `json:"lastUpdatedRaw,omitempty"`
	LastUpdated       time.Time `json:"lastUpdated,omitempty"`
	LastUpdatedParsed bool      `json:"lastUpdatedParsed"`
	InWindow          bool      `json:"inWindow"`

	// ArtifactMatched means the VEX entity and the inventory entity share the
	// same unique valid SHA-256.
	ArtifactMatched bool `json:"artifactMatched"`
	// WaiverEligible means every waiver condition holds for this evidence.
	WaiverEligible bool `json:"waiverEligible"`
	// Problems lists the failed waiver conditions / linkage problems.
	Problems []Reason `json:"problems,omitempty"`

	// Location is a stable pointer into the source document.
	Location string `json:"location"`
}

// docContext pairs a document with its per-document reference index.
type docContext struct {
	doc   Document
	index *entityIndex
}

// Audit adjudicates every finding against the supplied VEX documents. The
// returned judgment is independent of the order in which findings and
// documents are supplied. The input BOMs are only read.
func Audit(cfg Config) (*Report, error) {
	if cfg.Inventory == nil {
		return nil, errors.New("vexscope: Config.Inventory must not be nil")
	}
	if cfg.AuditTime.IsZero() {
		return nil, errors.New("vexscope: Config.AuditTime must be the fixed, non-zero audit time")
	}
	if cfg.Validity <= 0 {
		return nil, errors.New("vexscope: Config.Validity must be a positive duration")
	}

	allowed := make(map[string]struct{}, len(cfg.AllowedSources))
	for _, source := range cfg.AllowedSources {
		if id := strings.TrimSpace(source); id != "" {
			allowed[id] = struct{}{}
		}
	}

	inventoryIndex := buildIndex(cfg.Inventory)
	documents := make([]*docContext, 0, len(cfg.Documents))
	for i := range cfg.Documents {
		d := cfg.Documents[i]
		documents = append(documents, &docContext{
			doc:   d,
			index: buildIndex(d.BOM),
		})
	}

	report := &Report{
		AuditTime:      cfg.AuditTime,
		WindowStart:    cfg.AuditTime.Add(-cfg.Validity),
		ValidityWindow: cfg.Validity,
		AllowedSources: append([]string(nil), cfg.AllowedSources...),
		Results:        make([]*FindingResult, 0, len(cfg.Findings)),
	}

	for _, finding := range cfg.Findings {
		report.Results = append(report.Results, auditFinding(finding, inventoryIndex, documents, allowed, report.WindowStart, cfg.AuditTime))
	}
	return report, nil
}

func auditFinding(
	f Finding,
	inventoryIndex *entityIndex,
	documents []*docContext,
	allowed map[string]struct{},
	windowStart, auditTime time.Time,
) *FindingResult {
	result := &FindingResult{
		Finding:  f,
		Reasons:  []Reason{},
		Evidence: []*Evidence{},
	}

	// Resolve the finding's reference inside the inventory document only.
	inventoryResolution := inventoryIndex.resolve(f.ComponentRef)
	result.Inventory = inventorySummary(f.ComponentRef, inventoryResolution)

	var manualReasons []Reason
	switch inventoryResolution.status {
	case resolveNotFound:
		manualReasons = append(manualReasons, ReasonFindingComponentUnresolved)
	case resolveDuplicate:
		manualReasons = append(manualReasons, ReasonDuplicateReference)
	default:
		if inventoryResolution.digestReason != "" {
			manualReasons = append(manualReasons, inventoryResolution.digestReason)
		}
	}
	inventoryDigest := inventoryResolution.digest // empty unless exactly one valid SHA-256

	// Collect every advisory-identity match across every VEX document.
	for _, dc := range documents {
		if dc.doc.BOM == nil || dc.doc.BOM.Vulnerabilities == nil {
			continue
		}
		vulns := *dc.doc.BOM.Vulnerabilities
		for vi := range vulns {
			v := &vulns[vi]
			namespace, advisoryID := advisoryIdentity(v)
			if !identityMatches(f, namespace, advisoryID) {
				continue
			}
			if v.Affects == nil {
				continue
			}
			affects := *v.Affects
			for ai := range affects {
				affect := &affects[ai]
				ev := buildEvidence(dc, vi, v, ai, affect, inventoryDigest, allowed, windowStart, auditTime)
				result.Evidence = append(result.Evidence, ev)
				if ev.ManualReason != "" {
					manualReasons = append(manualReasons, ev.ManualReason)
				}
			}
		}
	}

	// Deterministic evidence ordering so output and reversal comparisons are
	// stable regardless of input slice order.
	sort.SliceStable(result.Evidence, func(i, j int) bool {
		return evidenceSortKey(result.Evidence[i]) < evidenceSortKey(result.Evidence[j])
	})

	// Data-quality defects on any entity relied upon for this finding require
	// a distinguishable human-review outcome and take precedence over policy
	// aggregation.
	if len(manualReasons) > 0 {
		result.Status = StatusManualReview
		result.Reasons = canonicalReasons(manualReasons)
		result.Messages = buildMessages(result)
		return result
	}

	var waiverEvidence, affectedEvidence []*Evidence
	for _, ev := range result.Evidence {
		if ev.WaiverEligible {
			waiverEvidence = append(waiverEvidence, ev)
		}
		if ev.ArtifactMatched && ev.SourceAllowed && ev.InWindow && ev.Stance == StanceAffected {
			affectedEvidence = append(affectedEvidence, ev)
		}
	}

	switch {
	case len(waiverEvidence) > 0 && len(affectedEvidence) > 0:
		// 证据冲突: trusted, in-window statements for the same artifact disagree.
		// The finding stays open; both evidence records are retained.
		result.Status = StatusOpen
		result.Conflict = true
		result.Reasons = []Reason{ReasonEvidenceConflict}
	case len(waiverEvidence) > 0:
		result.Status = StatusWaived
		result.Reasons = []Reason{}
	default:
		result.Status = StatusOpen
		if len(result.Evidence) == 0 {
			result.Reasons = []Reason{ReasonNoAdvisoryMatch}
		} else {
			var codes []Reason
			for _, ev := range result.Evidence {
				codes = append(codes, ev.Problems...)
			}
			result.Reasons = canonicalReasons(codes)
			if len(result.Reasons) == 0 {
				// Defensive: evidence exists but no condition was recorded as
				// failed; keep the finding open with an explicit code.
				result.Reasons = []Reason{ReasonNoAdvisoryMatch}
			}
		}
	}

	result.Messages = buildMessages(result)
	return result
}

func inventorySummary(ref string, r entityResolution) *InventoryRef {
	sum := &InventoryRef{
		Ref:        strings.TrimSpace(ref),
		Resolution: string(r.status),
		Candidates: len(r.entities),
		Reason:     r.digestReason,
	}
	if r.status == resolveOK && r.entity != nil {
		sum.NamePath = append([]string(nil), r.entity.namePath...)
		sum.IndexPath = append([]int(nil), r.entity.indexPath...)
	}
	if r.digestStatus == digestOK {
		sum.SHA256 = r.digest
		sum.Resolution = string(digestOK)
		sum.Reason = ""
	}
	if r.status == resolveDuplicate {
		sum.Resolution = string(ReasonDuplicateReference)
		sum.Reason = ReasonDuplicateReference
	}
	if r.status == resolveNotFound {
		sum.Resolution = string(ReasonFindingComponentUnresolved)
		sum.Reason = ReasonFindingComponentUnresolved
	}
	if r.digestReason != "" && r.status == resolveOK {
		sum.Resolution = string(r.digestReason)
	}
	return sum
}

// buildEvidence evaluates one identity-matching VEX affect target.
func buildEvidence(
	dc *docContext,
	vulnIndex int,
	v *cdx.Vulnerability,
	affectIndex int,
	affect *cdx.Affects,
	inventoryDigest string,
	allowed map[string]struct{},
	windowStart, auditTime time.Time,
) *Evidence {
	ev := &Evidence{
		DocumentSourceID:    strings.TrimSpace(dc.doc.SourceID),
		DocumentLocation:    strings.TrimSpace(dc.doc.Location),
		VulnerabilityBOMRef: strings.TrimSpace(v.BOMRef),
		VulnerabilityID:     strings.TrimSpace(v.ID),
		AffectRef:           strings.TrimSpace(affect.Ref),
		State:               analysisState(v),
		Stance:              stanceOf(v, affect),
		Location:            evidenceLocation(dc.doc, vulnIndex, v, affectIndex, affect),
		Problems:            []Reason{},
	}

	if v.Source != nil {
		ev.AdvisoryNamespace = strings.TrimSpace(v.Source.Name)
		ev.SelfReportedSourceURL = strings.TrimSpace(v.Source.URL)
	}
	if v.Analysis != nil {
		ev.Justification = strings.TrimSpace(string(v.Analysis.Justification))
		ev.LastUpdatedRaw = strings.TrimSpace(v.Analysis.LastUpdated)
	}

	_, ev.SourceAllowed = allowed[ev.DocumentSourceID]

	// Time validity is evaluated before entity linkage so the evidence record
	// always carries the parsed time and the specific time defect.
	evaluateTime(ev, windowStart, auditTime)

	// Resolve the affect reference strictly inside the VEX document.
	resolution := dc.index.resolve(affect.Ref)
	ev.Candidates = len(resolution.entities)

	switch resolution.status {
	case resolveNotFound:
		ev.Resolution = string(resolveNotFound)
		ev.Problems = append(ev.Problems, ReasonVEXReferenceUnresolved)
		return ev
	case resolveDuplicate:
		ev.Resolution = string(ReasonDuplicateReference)
		ev.ManualReason = ReasonDuplicateReference
		return ev
	}

	ev.ResolvedRef = resolution.ref
	if resolution.entity != nil {
		ev.ComponentNamePath = append([]string(nil), resolution.entity.namePath...)
		ev.ComponentIndexPath = append([]int(nil), resolution.entity.indexPath...)
	}

	switch resolution.digestStatus {
	case digestOK:
		ev.SHA256 = resolution.digest
		ev.Resolution = string(digestOK)
		if inventoryDigest != "" && resolution.digest == inventoryDigest {
			ev.ArtifactMatched = true
		} else if inventoryDigest == "" {
			// The inventory side is itself defective; the finding is routed to
			// manual review upstream.
		} else {
			// Same reference resolution path, but the artifacts differ: the
			// cross-document reference strings must not be compared directly.
			ev.Problems = append(ev.Problems, ReasonDigestMismatch)
		}
	case digestConflict:
		ev.Resolution = string(ReasonConflictingDigests)
		ev.ManualReason = ReasonConflictingDigests
		return ev
	case digestMissing:
		ev.Resolution = string(ReasonMissingDigest)
		ev.ManualReason = ReasonMissingDigest
		return ev
	case digestInvalid:
		ev.Resolution = string(ReasonInvalidDigest)
		ev.ManualReason = ReasonInvalidDigest
		return ev
	}

	if !ev.ArtifactMatched {
		return ev
	}

	// Same advisory identity (matched by the caller), same artifact (SHA-256).
	// Apply the remaining waiver conditions exactly as specified.
	if !ev.SourceAllowed {
		ev.Problems = append(ev.Problems, ReasonSourceNotAllowed)
	}
	// Time defects (missing, unparseable, future, stale) were recorded by
	// evaluateTime before linkage; they keep WaiverEligible false below.
	if ev.State != string(cdx.IASNotAffected) {
		ev.Problems = append(ev.Problems, ReasonStateNotNotAffected)
	}
	if ev.Justification == "" {
		ev.Problems = append(ev.Problems, ReasonMissingJustification)
	}
	ev.WaiverEligible = len(ev.Problems) == 0
	return ev
}

func evaluateTime(ev *Evidence, windowStart, auditTime time.Time) {
	if ev.LastUpdatedRaw == "" {
		ev.Problems = append(ev.Problems, ReasonMissingLastUpdated)
		return
	}
	parsed, ok := parseTimestamp(ev.LastUpdatedRaw)
	if !ok {
		ev.Problems = append(ev.Problems, ReasonUnparseableLastUpdated)
		return
	}
	ev.LastUpdated = parsed
	ev.LastUpdatedParsed = true
	if parsed.After(auditTime) {
		ev.Problems = append(ev.Problems, ReasonFutureLastUpdated)
		return
	}
	if parsed.Before(windowStart) {
		ev.Problems = append(ev.Problems, ReasonExpiredLastUpdated)
		return
	}
	ev.InWindow = true
}

// advisoryIdentity returns the self-reported namespace (Vulnerability.Source)
// and the advisory identifier of a VEX vulnerability. The source is used for
// namespace identification only.
func advisoryIdentity(v *cdx.Vulnerability) (namespace, advisoryID string) {
	advisoryID = strings.TrimSpace(v.ID)
	if v.Source != nil {
		namespace = strings.TrimSpace(v.Source.Name)
	}
	return namespace, advisoryID
}

func identityMatches(f Finding, vexNamespace, vexID string) bool {
	return normalizeNamespace(vexNamespace) == normalizeNamespace(f.Namespace) &&
		strings.TrimSpace(vexID) == strings.TrimSpace(f.AdvisoryID)
}

// normalizeNamespace canonicalises advisory namespace labels for comparison
// (trim + case folding). It does not interpret the value as a trust source.
func normalizeNamespace(namespace string) string {
	return strings.ToUpper(strings.TrimSpace(namespace))
}

func analysisState(v *cdx.Vulnerability) string {
	if v.Analysis == nil {
		return ""
	}
	return string(v.Analysis.State)
}

// stanceOf classifies the statement. An explicit "exploitable" analysis state
// or an affect target carrying status "affected" is an explicit affected claim;
// only state "not_affected" is a waiver stance.
func stanceOf(v *cdx.Vulnerability, affect *cdx.Affects) Stance {
	if v.Analysis != nil {
		switch v.Analysis.State {
		case cdx.IASNotAffected:
			return StanceNotAffected
		case cdx.IASExploitable:
			return StanceAffected
		}
	}
	if affect != nil && affect.Range != nil {
		versions := *affect.Range
		for i := range versions {
			if versions[i].Status == cdx.VulnerabilityStatusAffected {
				return StanceAffected
			}
		}
	}
	if v.Analysis == nil || v.Analysis.State == "" {
		return StanceUnknown
	}
	return StanceOther
}

func evidenceLocation(doc Document, vulnIndex int, v *cdx.Vulnerability, affectIndex int, affect *cdx.Affects) string {
	base := strings.TrimSpace(doc.Location)
	if base == "" {
		base = "source:" + strings.TrimSpace(doc.SourceID)
	}
	return fmt.Sprintf("%s#vulnerabilities[%d]/id=%s/affects[%d]/ref=%s/analysis",
		base, vulnIndex, strings.TrimSpace(v.ID), affectIndex, strings.TrimSpace(affect.Ref))
}

func evidenceSortKey(e *Evidence) string {
	if e == nil {
		return ""
	}
	return strings.Join([]string{
		e.DocumentSourceID,
		e.DocumentLocation,
		e.VulnerabilityID,
		e.AffectRef,
		e.LastUpdatedRaw,
		e.Location,
	}, "\x00")
}

// reasonPrecedence defines a stable, policy-oriented ordering for result codes.
var reasonPrecedence = map[Reason]int{
	ReasonFindingComponentUnresolved: 10,
	ReasonDuplicateReference:         11,
	ReasonConflictingDigests:         12,
	ReasonMissingDigest:              13,
	ReasonInvalidDigest:              14,
	ReasonNoAdvisoryMatch:            20,
	ReasonVEXReferenceUnresolved:     21,
	ReasonDigestMismatch:             22,
	ReasonSourceNotAllowed:           30,
	ReasonStateNotNotAffected:        31,
	ReasonMissingJustification:       32,
	ReasonMissingLastUpdated:         40,
	ReasonUnparseableLastUpdated:     41,
	ReasonFutureLastUpdated:          42,
	ReasonExpiredLastUpdated:         43,
	ReasonEvidenceConflict:           50,
}

// canonicalReasons returns the unique reason codes in deterministic order.
func canonicalReasons(codes []Reason) []Reason {
	seen := make(map[Reason]struct{}, len(codes))
	unique := make([]Reason, 0, len(codes))
	for _, code := range codes {
		if code == "" {
			continue
		}
		if _, ok := seen[code]; ok {
			continue
		}
		seen[code] = struct{}{}
		unique = append(unique, code)
	}
	sort.SliceStable(unique, func(i, j int) bool {
		pi, oki := reasonPrecedence[unique[i]]
		pj, okj := reasonPrecedence[unique[j]]
		if oki != okj {
			return oki
		}
		if pi != pj {
			return pi < pj
		}
		return unique[i] < unique[j]
	})
	return unique
}

// buildMessages renders a small deterministic human-readable audit trail.
func buildMessages(r *FindingResult) []string {
	messages := make([]string, 0, 1+len(r.Evidence))
	identity := fmt.Sprintf("%s/%s", strings.TrimSpace(r.Finding.Namespace), strings.TrimSpace(r.Finding.AdvisoryID))
	switch r.Status {
	case StatusWaived:
		messages = append(messages, fmt.Sprintf("finding %s ref=%s waived: %d qualifying not_affected evidence",
			identity, strings.TrimSpace(r.Finding.ComponentRef), countWaivers(r.Evidence)))
	case StatusManualReview:
		messages = append(messages, fmt.Sprintf("finding %s ref=%s requires manual review: %s",
			identity, strings.TrimSpace(r.Finding.ComponentRef), joinReasons(r.Reasons)))
	case StatusOpen:
		if r.Conflict {
			messages = append(messages, fmt.Sprintf("finding %s ref=%s remains OPEN with evidence conflict (%s): "+
				"trusted in-window affected and not_affected statements disagree; both retained",
				identity, strings.TrimSpace(r.Finding.ComponentRef), ReasonEvidenceConflict))
		} else {
			messages = append(messages, fmt.Sprintf("finding %s ref=%s remains open: %s",
				identity, strings.TrimSpace(r.Finding.ComponentRef), joinReasons(r.Reasons)))
		}
	}
	for _, ev := range r.Evidence {
		messages = append(messages, fmt.Sprintf(
			"evidence source=%q allowed=%t ns=%q id=%s ref=%s digest=%s state=%s lastUpdated=%q inWindow=%t matched=%t eligible=%t manual=%s location=%s problems=%s",
			ev.DocumentSourceID, ev.SourceAllowed, ev.AdvisoryNamespace, ev.VulnerabilityID, ev.AffectRef,
			ev.SHA256, ev.State, ev.LastUpdatedRaw, ev.InWindow, ev.ArtifactMatched, ev.WaiverEligible,
			ev.ManualReason, ev.Location, joinReasons(ev.Problems)))
	}
	return messages
}

func countWaivers(evidence []*Evidence) int {
	n := 0
	for _, ev := range evidence {
		if ev.WaiverEligible {
			n++
		}
	}
	return n
}

func joinReasons(codes []Reason) string {
	if len(codes) == 0 {
		return "-"
	}
	parts := make([]string, 0, len(codes))
	for _, code := range codes {
		parts = append(parts, string(code))
	}
	return strings.Join(parts, ",")
}
