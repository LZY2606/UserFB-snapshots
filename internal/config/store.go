// Package config stores per-pen-device pressure configurations.
//
// Every successful save creates a new immutable version with a monotonically
// increasing integer id; a running stroke keeps the version snapshot it took
// at pointer-down, so a save only ever affects the next stroke.
package config

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"sync"

	"penpressure/internal/pressure"
)

// DeviceConfig is one published, immutable version of a device's settings.
type DeviceConfig struct {
	DeviceID string         `json:"deviceId"`
	Version  int64          `json:"version"`
	Curve    pressure.Curve `json:"curve"`
	Press    float64        `json:"press"`
	Release  float64        `json:"release"`
}

// SaveRequest is the body of a publish request. ExpectedVersion enables
// optimistic concurrency: an out-of-order response carrying a stale base
// version can never overwrite a newer published configuration.
// ExpectedVersion == 0 means "no version exists yet" (create the first one).
type SaveRequest struct {
	DeviceID        string         `json:"deviceId"`
	ExpectedVersion int64          `json:"expectedVersion"`
	Curve           pressure.Curve `json:"curve"`
	Press           float64        `json:"press"`
	Release         float64        `json:"release"`
}

var (
	ErrDeviceID     = errors.New("device id must be a non-empty explicit string")
	ErrConflict     = errors.New("configuration was modified by a newer save; stale response rejected")
	ErrNoSuchDevice = errors.New("no configuration exists for this device yet")
)

func validate(req SaveRequest) error {
	if req.DeviceID == "" {
		return ErrDeviceID
	}
	if err := pressure.ValidateCurve(req.Curve); err != nil {
		return err
	}
	m, err := pressure.NewContactMachine(req.Press, req.Release)
	if err != nil {
		return err
	}
	_ = m
	return nil
}

// Store is the file-backed configuration store. It is safe for concurrent use.
type Store struct {
	mu   sync.Mutex
	path string
	// data maps device id to its full ordered history of published versions.
	data map[string][]DeviceConfig
}

// OpenStore loads (or creates) the store at dir/config.json, writing through a
// temp file plus rename so a crash never leaves a half-written document.
func OpenStore(dir string) (*Store, error) {
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, err
	}
	s := &Store{
		path: filepath.Join(dir, "config.json"),
		data: map[string][]DeviceConfig{},
	}
	bytes, err := os.ReadFile(s.path)
	switch {
	case errors.Is(err, os.ErrNotExist):
		// Empty store is fine; the first save creates the file.
	case err != nil:
		return nil, err
	default:
		if err := json.Unmarshal(bytes, &s.data); err != nil {
			return nil, fmt.Errorf("corrupt config store %s: %w", s.path, err)
		}
	}
	return s, nil
}

// Persist flushes the whole store atomically. Caller must hold s.mu.
func (s *Store) persistLocked() error {
	bytes, err := json.MarshalIndent(s.data, "", "  ")
	if err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, bytes, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, s.path)
}

// Save validates and publishes a new version.
//
// The whole request is validated before any state changes, so an invalid
// draft is rejected outright and no partial curve or threshold pair is ever
// published. A stale ExpectedVersion (a late response to an older save) is
// rejected with ErrConflict and cannot overwrite the current version.
func (s *Store) Save(req SaveRequest) (DeviceConfig, error) {
	if err := validate(req); err != nil {
		return DeviceConfig{}, err
	}
	s.mu.Lock()
	defer s.mu.Unlock()

	history := s.data[req.DeviceID]
	var current int64
	if n := len(history); n > 0 {
		current = history[n-1].Version
	}
	if req.ExpectedVersion != current {
		return DeviceConfig{}, fmt.Errorf("%w: expected base %d, current %d",
			ErrConflict, req.ExpectedVersion, current)
	}
	next := DeviceConfig{
		DeviceID: req.DeviceID,
		Version:  current + 1,
		Curve:    append(pressure.Curve(nil), req.Curve...),
		Press:    req.Press,
		Release:  req.Release,
	}
	s.data[req.DeviceID] = append(history, next)
	if err := s.persistLocked(); err != nil {
		// Roll back the in-memory change so the two views stay consistent.
		s.data[req.DeviceID] = history
		return DeviceConfig{}, err
	}
	return next, nil
}

// Latest returns the currently published configuration of a device.
func (s *Store) Latest(deviceID string) (DeviceConfig, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	history := s.data[deviceID]
	if len(history) == 0 {
		return DeviceConfig{}, ErrNoSuchDevice
	}
	return history[len(history)-1], nil
}

// Version returns a specific published version, which is what an in-flight
// stroke keeps referring to even after newer versions get published.
func (s *Store) Version(deviceID string, version int64) (DeviceConfig, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, cfg := range s.data[deviceID] {
		if cfg.Version == version {
			return cfg, nil
		}
	}
	return DeviceConfig{}, fmt.Errorf("%w: device %q version %d", ErrNoSuchDevice, deviceID, version)
}

// Devices lists every configured device id in stable order.
func (s *Store) Devices() []string {
	s.mu.Lock()
	defer s.mu.Unlock()
	ids := make([]string, 0, len(s.data))
	for id := range s.data {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	return ids
}

// History returns all published versions of a device, oldest first.
func (s *Store) History(deviceID string) []DeviceConfig {
	s.mu.Lock()
	defer s.mu.Unlock()
	src := s.data[deviceID]
	out := make([]DeviceConfig, len(src))
	copy(out, src)
	return out
}
