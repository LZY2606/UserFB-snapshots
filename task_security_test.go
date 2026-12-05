package toml_test

import (
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"sync/atomic"
	"testing"

	"github.com/BurntSushi/toml"
	"github.com/BurntSushi/toml/task_review/taskcheck"
)

// Fixed local labels for the security contract cases. The markers are
// non-ASCII sentinels that must never appear on the public diagnostic path.
const (
	taskMarkerLabel  = "étiquette-面板" // benign preceding line content
	taskMarkerSecret = "détail-机密-9f" // third-party error text
	taskMarkerKey    = "clé"            // non-ASCII key name

	taskSyntaxInput = `"` + taskMarkerKey + `" = '` + taskMarkerLabel + `'
note = "ok"
mode = [
`
	taskMismatchInput = `"` + taskMarkerKey + `" = '` + taskMarkerLabel + `'
count = 'texte'
`
	taskTextInput = `"` + taskMarkerKey + `" = '` + taskMarkerLabel + `'
note = "ok"
stamp = 'valeur'
`
)

type taskMismatchConfig struct {
	Label string `toml:"clé"`
	Count int    `toml:"count"`
}

type taskTextConfig struct {
	Label string            `toml:"clé"`
	Stamp *taskGuardedValue `toml:"stamp"`
}

// taskCalls records how often the third-party error's text is requested.
type taskCalls struct {
	errorCalls  atomic.Int64
	formatCalls atomic.Int64
}

// taskGuardedValue is an encoding.TextUnmarshaler whose ordinary failure
// returns an error that records every Error and Format call.
type taskGuardedValue struct{ calls *taskCalls }

func (g *taskGuardedValue) UnmarshalText([]byte) error {
	return &taskGuardedError{calls: g.calls}
}

type taskGuardedError struct{ calls *taskCalls }

func (e *taskGuardedError) Error() string {
	e.calls.errorCalls.Add(1)
	return "third-party detail: " + taskMarkerSecret
}

func (e *taskGuardedError) Format(s fmt.State, verb rune) {
	e.calls.formatCalls.Add(1)
	fmt.Fprintf(s, "third-party detail: %s", taskMarkerSecret)
}

func TestTaskSecurityContract(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Multi-line syntax error after a benign non-ASCII line.
		var syntaxCfg map[string]any
		_, err := toml.Decode(taskSyntaxInput, &syntaxCfg)
		c.Check(err != nil, "syntax input: expected an error")

		var pe toml.ParseError
		c.Check(errors.As(err, &pe), "syntax input: expected ParseError, got %T", err)
		c.Check(pe.Position.Line == 3, "syntax error line = %d, want 3", pe.Position.Line)

		diag, ok := toml.DiagnosticOf(err)
		c.Check(ok, "syntax input: DiagnosticOf found no diagnostic")
		c.Check(diag.Kind == toml.DiagSyntax, "syntax kind = %v, want %v", diag.Kind, toml.DiagSyntax)
		c.Check(diag.Phase == toml.DiagPhaseParse, "syntax phase = %v, want %v", diag.Phase, toml.DiagPhaseParse)
		c.Check(diag.HasPosition, "syntax diagnostic: position should be known")
		c.Check(diag.Position == pe.Position,
			"syntax diagnostic position %+v != ParseError position %+v", diag.Position, pe.Position)
		c.Check(diag.Position == pe.Diagnostic().Position,
			"DiagnosticOf and ParseError.Diagnostic disagree: %+v vs %+v", diag.Position, pe.Diagnostic().Position)

		pub := diag.String()
		c.Check(!strings.Contains(pub, taskMarkerLabel), "public diagnostic leaks input line: %q", pub)
		c.Check(!strings.Contains(pub, taskMarkerKey), "public diagnostic leaks key name: %q", pub)
		c.Check(!strings.Contains(pub, pe.Message), "public diagnostic leaks parser message: %q", pub)
		c.Check(diag.Hint() != "", "syntax diagnostic: no guidance")

		js, jerr := json.Marshal(diag)
		c.Check(jerr == nil, "syntax diagnostic: JSON marshal: %v", jerr)
		c.Check(!strings.Contains(string(js), taskMarkerLabel), "diagnostic JSON leaks input: %s", js)
		c.Check(!strings.Contains(string(js), taskMarkerKey), "diagnostic JSON leaks key name: %s", js)
		c.Check(strings.Contains(string(js), `"kind":"syntax"`), "diagnostic JSON missing kind label: %s", js)

		// The developer view keeps the full context, including the
		// preceding non-ASCII line.
		c.Check(strings.Contains(pe.ErrorWithPosition(), taskMarkerLabel),
			"developer view lost the preceding line: %q", pe.ErrorWithPosition())

		// Multi-line reflection type mismatch in the decode phase.
		var mismatchCfg taskMismatchConfig
		_, err = toml.Decode(taskMismatchInput, &mismatchCfg)
		c.Check(err != nil, "mismatch input: expected an error")

		diag, ok = toml.DiagnosticOf(err)
		c.Check(ok, "mismatch input: DiagnosticOf found no diagnostic")
		c.Check(diag.Kind == toml.DiagTypeMismatch, "mismatch kind = %v, want %v", diag.Kind, toml.DiagTypeMismatch)
		c.Check(diag.Phase == toml.DiagPhaseDecode, "mismatch phase = %v, want %v", diag.Phase, toml.DiagPhaseDecode)
		c.Check(diag.HasPosition && diag.Position.Line == 2,
			"mismatch diagnostic position = %+v (known %v), want line 2", diag.Position, diag.HasPosition)

		pub = diag.String()
		c.Check(!strings.Contains(pub, taskMarkerLabel), "mismatch diagnostic leaks input: %q", pub)
		c.Check(!strings.Contains(pub, "count"), "mismatch diagnostic leaks key name: %q", pub)
		c.Check(!strings.Contains(pub, "texte"), "mismatch diagnostic leaks value: %q", pub)

		js, jerr = json.Marshal(diag)
		c.Check(jerr == nil, "mismatch diagnostic: JSON marshal: %v", jerr)
		c.Check(!strings.Contains(string(js), "count"), "mismatch JSON leaks key name: %s", js)
		c.Check(!strings.Contains(string(js), "texte"), "mismatch JSON leaks value: %s", js)

		// The developer error text keeps the key context.
		c.Check(strings.Contains(err.Error(), "count"), "developer error lost key context: %q", err.Error())
		c.Check(strings.Contains(err.Error(), "incompatible types"),
			"developer error lost detail: %q", err.Error())

		// Decoder errors without a source position are explicitly unknown.
		_, err = toml.Decode(taskMismatchInput, 3)
		c.Check(err != nil, "non-pointer destination: expected an error")
		diag, ok = toml.DiagnosticOf(err)
		c.Check(ok, "non-pointer destination: DiagnosticOf found no diagnostic")
		c.Check(diag.Kind == toml.DiagTypeMismatch, "non-pointer kind = %v, want %v", diag.Kind, toml.DiagTypeMismatch)
		c.Check(diag.Phase == toml.DiagPhaseDecode, "non-pointer phase = %v, want %v", diag.Phase, toml.DiagPhaseDecode)
		c.Check(!diag.HasPosition, "non-pointer diagnostic: position should be unknown")
		c.Check(strings.Contains(diag.String(), "unknown"),
			"unknown position not identified in %q", diag.String())
		js, jerr = json.Marshal(diag)
		c.Check(jerr == nil, "non-pointer diagnostic: JSON marshal: %v", jerr)
		c.Check(strings.Contains(string(js), `"position":null`),
			"unknown position not null in JSON: %s", js)

		// Ordinary TextUnmarshaler failure: the public path only records an
		// opaque reason and never asks the third-party error for text.
		calls := &taskCalls{}
		textCfg := taskTextConfig{Stamp: &taskGuardedValue{calls: calls}}
		_, err = toml.Decode(taskTextInput, &textCfg)
		c.Check(err != nil, "text input: expected an error")

		var peText toml.ParseError
		c.Check(errors.As(err, &peText), "text input: expected ParseError, got %T", err)
		c.Check(strings.Contains(peText.Message, taskMarkerSecret),
			"developer view lost third-party message: %q", peText.Message)
		var guarded *taskGuardedError
		c.Check(errors.As(err, &guarded), "Unwrap chain lost the third-party error")

		diag, ok = toml.DiagnosticOf(err)
		c.Check(ok, "text input: DiagnosticOf found no diagnostic")
		c.Check(diag.Kind == toml.DiagOpaque, "text kind = %v, want %v", diag.Kind, toml.DiagOpaque)
		c.Check(diag.Phase == toml.DiagPhaseDecode, "text phase = %v, want %v", diag.Phase, toml.DiagPhaseDecode)
		c.Check(diag.HasPosition && diag.Position == peText.Position,
			"text diagnostic position %+v (known %v) != ParseError position %+v",
			diag.Position, diag.HasPosition, peText.Position)
		c.Check(diag.Hint() != "", "opaque diagnostic: no guidance")

		// Exercise the public path only; it must not call Error or Format
		// on the third-party error, nor expose its text.
		calls.errorCalls.Store(0)
		calls.formatCalls.Store(0)

		diagPub, okPub := toml.DiagnosticOf(err)
		pub = diagPub.String()
		hint := diagPub.Hint()
		formatted := fmt.Sprintf("%v %s", diagPub, diagPub)
		js, jerr = json.Marshal(diagPub)
		c.Check(jerr == nil, "opaque diagnostic: JSON marshal: %v", jerr)

		c.Check(okPub, "text input: second DiagnosticOf found no diagnostic")
		c.Check(calls.errorCalls.Load() == 0,
			"public path called the third-party Error() %d times", calls.errorCalls.Load())
		c.Check(calls.formatCalls.Load() == 0,
			"public path called the third-party Format() %d times", calls.formatCalls.Load())
		c.Check(!strings.Contains(pub, taskMarkerSecret), "opaque diagnostic leaks reason: %q", pub)
		c.Check(!strings.Contains(hint, taskMarkerSecret), "opaque hint leaks reason: %q", hint)
		c.Check(!strings.Contains(formatted, taskMarkerSecret), "formatted diagnostic leaks reason: %q", formatted)
		c.Check(!strings.Contains(string(js), taskMarkerSecret), "opaque JSON leaks reason: %s", js)
		c.Check(!strings.Contains(string(js), taskMarkerLabel), "opaque JSON leaks input: %s", js)

		// Errors from outside this package carry no diagnostic.
		_, ok = toml.DiagnosticOf(errors.New(taskMarkerSecret))
		c.Check(!ok, "foreign error should not carry a diagnostic")
		_, ok = toml.DiagnosticOf(nil)
		c.Check(!ok, "nil error should not carry a diagnostic")
	})
}
