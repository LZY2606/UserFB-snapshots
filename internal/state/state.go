// Package state validates persisted editor documents on the server side.
// It mirrors the constraints the browser core enforces so that malformed
// textbook data cannot be stored and later shown inconsistently.
package state

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"sort"
	"strings"
	"unicode/utf8"
)

const (
	MaxRuleCells = 3
	BrailleFirst = 0x2800
	BrailleLast  = 0x28FF
)

var ErrInvalid = errors.New("invalid document")

type Rule struct {
	ID        string `json:"id"`
	Source    string `json:"source"`
	Cells     string `json:"cells"`
	Priority  int    `json:"priority"`
	WholeWord bool   `json:"wholeWord"`
}

type Choice struct {
	Cells      string   `json:"cells"`
	Source     string   `json:"source"`
	Candidates []string `json:"candidates,omitempty"`
	DecidedAt  string   `json:"decidedAt,omitempty"`
}

type Document struct {
	Schema       int             `json:"schema"`
	ID           string          `json:"id"`
	Name         string          `json:"name,omitempty"`
	Rules        json.RawMessage `json:"rules"`
	RulesVersion string          `json:"rulesVersion"`
	Text         string          `json:"text"`
	Choices      []Choice        `json:"choices"`
}

// Validate returns a normalized copy of the document and its rule version.
// Unknown fields are dropped by the round trip through the typed model.
func Validate(raw []byte) (Document, error) {
	var doc Document
	dec := json.NewDecoder(strings.NewReader(string(raw)))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&doc); err != nil {
		return Document{}, fmt.Errorf("%w: %v", ErrInvalid, err)
	}
	if doc.Schema != 1 {
		return Document{}, fmt.Errorf("%w: schema must be 1", ErrInvalid)
	}
	if len(doc.ID) == 0 || len(doc.ID) > 64 {
		return Document{}, fmt.Errorf("%w: id must be 1..64 characters", ErrInvalid)
	}
	rules, err := ParseRules(doc.Rules)
	if err != nil {
		return Document{}, err
	}
	if _, err := utf8Valid(doc.Text); err != nil {
		return Document{}, err
	}
	seen := map[string]bool{}
	for i, c := range doc.Choices {
		if c.Cells == "" || c.Source == "" {
			return Document{}, fmt.Errorf("%w: choice %d needs cells and source", ErrInvalid, i)
		}
		key := c.Cells + "\x00" + c.Source
		if seen[key] {
			return Document{}, fmt.Errorf("%w: duplicate choice %d", ErrInvalid, i)
		}
		seen[key] = true
	}
	if doc.Choices == nil {
		doc.Choices = []Choice{}
	}
	canonRules, err := json.Marshal(rules)
	if err != nil {
		return Document{}, err
	}
	doc.Rules = canonRules
	doc.RulesVersion = RulesVersion(rules)
	return doc, nil
}

func utf8Valid(s string) (string, error) {
	if !utf8.ValidString(s) {
		return "", fmt.Errorf("%w: text is not valid UTF-8", ErrInvalid)
	}
	return s, nil
}

func ParseRules(raw json.RawMessage) ([]Rule, error) {
	var rules []Rule
	if len(raw) == 0 {
		return []Rule{}, nil
	}
	dec := json.NewDecoder(strings.NewReader(string(raw)))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&rules); err != nil {
		return nil, fmt.Errorf("%w: rules: %v", ErrInvalid, err)
	}
	ids := map[string]bool{}
	for i, r := range rules {
		if r.ID == "" {
			return nil, fmt.Errorf("%w: rule %d has empty id", ErrInvalid, i)
		}
		if ids[r.ID] {
			return nil, fmt.Errorf("%w: duplicate rule id %q", ErrInvalid, r.ID)
		}
		ids[r.ID] = true
		if r.Source == "" {
			return nil, fmt.Errorf("%w: rule %q has empty source", ErrInvalid, r.ID)
		}
		cells := []rune(r.Cells)
		if len(cells) < 1 || len(cells) > MaxRuleCells {
			return nil, fmt.Errorf("%w: rule %q cells must be 1..%d code points", ErrInvalid, r.ID, MaxRuleCells)
		}
		for _, c := range cells {
			if c < BrailleFirst || c > BrailleLast {
				return nil, fmt.Errorf("%w: rule %q has non-braille cell U+%04X", ErrInvalid, r.ID, c)
			}
		}
	}
	sort.Slice(rules, func(i, j int) bool { return rules[i].ID < rules[j].ID })
	if rules == nil {
		rules = []Rule{}
	}
	return rules, nil
}

// RulesVersion is a stable digest of the rule table, so a reopened document
// can tell whether the textbook author's rules changed since it was saved.
func RulesVersion(rules []Rule) string {
	sorted := make([]Rule, len(rules))
	copy(sorted, rules)
	sort.Slice(sorted, func(i, j int) bool { return sorted[i].ID < sorted[j].ID })
	canon, _ := json.Marshal(sorted)
	sum := sha256.Sum256(canon)
	return "sha256:" + hex.EncodeToString(sum[:])[:16]
}

// ChoicesByCells returns the manual disambiguation choice for a cells string.
func ChoicesByCells(doc Document, cells string) (Choice, bool) {
	for _, c := range doc.Choices {
		if c.Cells == cells {
			return c, true
		}
	}
	return Choice{}, false
}
