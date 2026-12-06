package config

import (
	"errors"
	"testing"

	"penpressure/internal/pressure"
)

func validCurve() pressure.Curve {
	return pressure.Curve{{In: 0, Out: 0}, {In: 0.5, Out: 0.2}, {In: 1, Out: 1}}
}

func TestSavePublishesMonotonicVersionsAndPersists(t *testing.T) {
	dir := t.TempDir()
	store, err := OpenStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	req := SaveRequest{DeviceID: "pen-a", ExpectedVersion: 0, Curve: validCurve(), Press: 0.3, Release: 0.1}
	v1, err := store.Save(req)
	if err != nil {
		t.Fatal(err)
	}
	if v1.Version != 1 {
		t.Fatalf("first version = %d, want 1", v1.Version)
	}
	req.ExpectedVersion = 1
	req.Press = 0.4
	v2, err := store.Save(req)
	if err != nil {
		t.Fatal(err)
	}
	if v2.Version != 2 {
		t.Fatalf("second version = %d, want 2", v2.Version)
	}
	// Reopen: the file must contain both published versions.
	reopened, err := OpenStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	latest, err := reopened.Latest("pen-a")
	if err != nil {
		t.Fatal(err)
	}
	if latest.Version != 2 || latest.Press != 0.4 {
		t.Fatalf("reloaded latest = %+v", latest)
	}
	old, err := reopened.Version("pen-a", 1)
	if err != nil {
		t.Fatal(err)
	}
	if old.Press != 0.3 {
		t.Fatalf("version 1 should remain immutable, got press %v", old.Press)
	}
}

func TestInvalidDraftIsRejectedWholesale(t *testing.T) {
	store, _ := OpenStore(t.TempDir())
	bad := SaveRequest{
		DeviceID: "pen-a", ExpectedVersion: 0,
		Curve:   pressure.Curve{{In: 0, Out: 0}, {In: 0.5, Out: 0.9}, {In: 0.4, Out: 1}, {In: 1, Out: 1}},
		Press:   0.2,
		Release: 0.1,
	}
	if _, err := store.Save(bad); err == nil {
		t.Fatal("non-increasing curve must be rejected, not half-published")
	}
	if _, err := store.Latest("pen-a"); err != ErrNoSuchDevice {
		t.Fatalf("no version may exist after rejected save, got %v", err)
	}
	bad.Press, bad.Release = 0.1, 0.1
	bad.Curve = validCurve()
	if _, err := store.Save(bad); err == nil {
		t.Fatal("press == release must be rejected")
	}
}

func TestStaleResponseCannotOverwriteNewerConfig(t *testing.T) {
	store, _ := OpenStore(t.TempDir())
	base := SaveRequest{DeviceID: "pen-a", ExpectedVersion: 0, Curve: validCurve(), Press: 0.3, Release: 0.1}
	if _, err := store.Save(base); err != nil {
		t.Fatal(err)
	}
	// A newer save lands first...
	newer := base
	newer.ExpectedVersion = 1
	newer.Press = 0.4
	if _, err := store.Save(newer); err != nil {
		t.Fatal(err)
	}
	// ...then an out-of-order response based on the old version arrives.
	stale := base
	stale.ExpectedVersion = 1 // same base number the older request carried
	stale.Press = 0.9
	if _, err := store.Save(stale); !errors.Is(err, ErrConflict) {
		t.Fatalf("stale save must conflict, got %v", err)
	}
	latest, _ := store.Latest("pen-a")
	if latest.Version != 2 || latest.Press != 0.4 {
		t.Fatalf("stale response overwrote newer config: %+v", latest)
	}
}

func TestPerDeviceConfigurationsAreIndependent(t *testing.T) {
	store, _ := OpenStore(t.TempDir())
	if _, err := store.Save(SaveRequest{DeviceID: "pen-a", ExpectedVersion: 0, Curve: validCurve(), Press: 0.3, Release: 0.1}); err != nil {
		t.Fatal(err)
	}
	if _, err := store.Save(SaveRequest{DeviceID: "pen-b", ExpectedVersion: 0, Curve: validCurve(), Press: 0.5, Release: 0.2}); err != nil {
		t.Fatal(err)
	}
	a, _ := store.Latest("pen-a")
	b, _ := store.Latest("pen-b")
	if a.Version != 1 || b.Version != 1 || a.Press == b.Press {
		t.Fatalf("devices must keep independent configs: %+v %+v", a, b)
	}
}
