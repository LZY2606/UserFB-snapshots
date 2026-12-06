package pressure

import (
	"errors"
	"math"
)

// ErrThreshold is returned when the split contact thresholds are invalid.
var ErrThreshold = errors.New("press threshold must be greater than release threshold, both within [0,1]")

// ContactMachine implements hysteresis on the *raw* pressure signal.
// Curve mapping is never fed into this comparison.
//
// Initial state is not-contacted. A value >= press makes contact; once
// contacted, only a value <= release breaks it; values in the dead band
// between the two thresholds keep the previous state so boundary chatter
// cannot flip the state back and forth.
type ContactMachine struct {
	pressed bool
	press   float64
	release float64
}

// NewContactMachine rejects every pair where press is not strictly greater
// than release (including equal values and out-of-range numbers).
func NewContactMachine(press, release float64) (*ContactMachine, error) {
	if math.IsNaN(press) || math.IsNaN(release) ||
		press < 0 || press > 1 || release < 0 || release > 1 ||
		!(press > release) {
		return nil, ErrThreshold
	}
	return &ContactMachine{press: press, release: release}, nil
}

// Pressed reports the current contact state.
func (m *ContactMachine) Pressed() bool { return m.pressed }

// Press and release threshold accessors (used when snapshotting a stroke).
func (m *ContactMachine) Press() float64   { return m.press }
func (m *ContactMachine) Release() float64 { return m.release }

// Update feeds one raw pressure sample and returns the resulting state.
func (m *ContactMachine) Update(raw float64) bool {
	if !m.pressed && raw >= m.press {
		m.pressed = true
	} else if m.pressed && raw <= m.release {
		m.pressed = false
	}
	return m.pressed
}
