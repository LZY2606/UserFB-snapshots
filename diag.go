package toml

import (
	"encoding/json"
	"errors"
	"fmt"
)

// DiagKind is a stable, fixed classification of a TOML error.
//
// The kinds are deliberately coarse so they can be shown in contexts that
// must not see the input document, key names, or third-party error text,
// such as status dashboards for unprivileged users.
type DiagKind int

const (
	// DiagSyntax is an error in the TOML syntax itself, reported by the
	// parser.
	DiagSyntax DiagKind = iota

	// DiagTypeMismatch is a mismatch between a TOML value and the Go
	// destination type it is decoded to, reported through reflection.
	DiagTypeMismatch

	// DiagConversion is a failure to convert a TOML value to the Go
	// destination value, including custom Unmarshaler conversions.
	DiagConversion

	// DiagOpaque is a failure reported by custom third-party code such as
	// encoding.TextUnmarshaler. The underlying reason is third-party text
	// and is intentionally not exposed on the public path.
	DiagOpaque
)

// String returns the fixed label for the kind.
func (k DiagKind) String() string {
	switch k {
	case DiagSyntax:
		return "syntax"
	case DiagTypeMismatch:
		return "type-mismatch"
	case DiagConversion:
		return "conversion"
	case DiagOpaque:
		return "opaque"
	default:
		return "unknown"
	}
}

// DiagPhase is the processing phase an error was produced in.
type DiagPhase int

const (
	// DiagPhaseParse is the syntax parsing phase.
	DiagPhaseParse DiagPhase = iota

	// DiagPhaseDecode is the decoding (unification) phase.
	DiagPhaseDecode
)

// String returns the fixed label for the phase.
func (p DiagPhase) String() string {
	switch p {
	case DiagPhaseParse:
		return "parse"
	case DiagPhaseDecode:
		return "decode"
	default:
		return "unknown"
	}
}

// Diagnostic is a stable, sanitized description of a TOML error.
//
// It contains only fixed enumerations and bounded position values: it never
// refers to the input document, key names, the original error chain, or
// third-party error text, and is safe to display to users who are not
// allowed to see the TOML input. Use [DiagnosticOf] to extract it from an
// error returned by this package.
//
// The position is the same line, column, and length as reported by
// [ParseError] when a source position is known; HasPosition is false when
// the error has no meaningful source position.
type Diagnostic struct {
	Kind  DiagKind  // Fixed classification of the error.
	Phase DiagPhase // Phase the error was produced in.

	Position    Position // Source position; only meaningful if HasPosition.
	HasPosition bool     // Whether Position is known.
}

// String returns a short fixed-format description built only from the
// enumerations and position values.
func (d Diagnostic) String() string {
	loc := "unknown position"
	if d.HasPosition {
		loc = fmt.Sprintf("line %d, column %d", d.Position.Line, d.Position.Col)
	}
	return fmt.Sprintf("toml: %s error in %s phase (%s)", d.Kind, d.Phase, loc)
}

// Hint returns short fixed guidance based on the diagnostic kind, or an
// empty string if there is none.
func (d Diagnostic) Hint() string {
	switch d.Kind {
	case DiagSyntax:
		return "check the TOML syntax at the reported position"
	case DiagTypeMismatch:
		return "make the Go destination type match the TOML value"
	case DiagConversion:
		return "make sure the TOML value can be converted to the destination type"
	case DiagOpaque:
		return "the value was rejected by a custom decoder; check the expected value format"
	default:
		return ""
	}
}

// MarshalJSON encodes the diagnostic using only the fixed enumeration
// labels and bounded position values. The position is null when unknown.
func (d Diagnostic) MarshalJSON() ([]byte, error) {
	j := struct {
		Kind     string `json:"kind"`
		Phase    string `json:"phase"`
		Position *struct {
			Line  int `json:"line"`
			Col   int `json:"col"`
			Start int `json:"start"`
			Len   int `json:"len"`
		} `json:"position"`
		Hint string `json:"hint,omitempty"`
	}{
		Kind:  d.Kind.String(),
		Phase: d.Phase.String(),
		Hint:  d.Hint(),
	}
	if d.HasPosition {
		j.Position = &struct {
			Line  int `json:"line"`
			Col   int `json:"col"`
			Start int `json:"start"`
			Len   int `json:"len"`
		}{d.Position.Line, d.Position.Col, d.Position.Start, d.Position.Len}
	}
	return json.Marshal(j)
}

// diagnosticCarrier is implemented by errors produced in this package that
// recorded a public diagnostic. The method is unexported so that errors
// from other packages can never satisfy it, keeping DiagnosticOf free of
// third-party data.
type diagnosticCarrier interface{ tomlDiagnostic() Diagnostic }

// DiagnosticOf extracts the stable public diagnostic recorded for an error
// returned by this package. The second return value is false if err does
// not carry a diagnostic.
//
// The returned Diagnostic is a plain value: it does not refer to err, its
// error chain, the input document, or any third-party text.
func DiagnosticOf(err error) (Diagnostic, bool) {
	var c diagnosticCarrier
	if errors.As(err, &c) {
		return c.tomlDiagnostic(), true
	}
	return Diagnostic{}, false
}

// decodeError carries a public diagnostic for decoder errors that are not
// ParseErrors. The message keeps the exact historical text.
type decodeError struct {
	msg  string
	diag Diagnostic
}

func (e decodeError) Error() string              { return e.msg }
func (e decodeError) tomlDiagnostic() Diagnostic { return e.diag }
