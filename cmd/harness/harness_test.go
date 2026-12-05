package main

import (
	"bytes"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// TestHarnessRoundTrip verifies the JSON protocol the JavaScript checks use to
// drive the real Go engine. It builds the binary and execs it.
func TestHarnessRoundTrip(t *testing.T) {
	binPath := filepath.Join(t.TempDir(), "harness")
	build := exec.Command("go", "build", "-o", binPath, ".")
	build.Env = envWithGoCache()
	if out, err := build.CombinedOutput(); err != nil {
		t.Fatalf("build failed: %v\n%s", err, out)
	}
	input := `{"commands":[{"op":"create","session":"s1"},{"op":"start","session":"s1","request":"r1"},{"op":"advance","session":"s1","to":40},{"op":"cancel","session":"s1","request":"r1"},{"op":"retry","session":"s1","request":"r2"},{"op":"lateComplete","session":"s1","request":"r1"},{"op":"advance","session":"s1","by":40},{"op":"replay","session":"s1"}]}`
	cmd := exec.Command(binPath)
	cmd.Stdin = strings.NewReader(input)
	cmd.Env = envWithGoCache()
	out, err := cmd.Output()
	if err != nil {
		t.Fatalf("harness failed to run: %v", err)
	}
	var got output
	if err := json.Unmarshal(out, &got); err != nil {
		t.Fatalf("invalid JSON: %v (%s)", err, out)
	}
	if !got.OK {
		t.Fatalf("harness reported error: %s", got.Error)
	}
	if len(got.Results) != 8 {
		t.Fatalf("results = %d", len(got.Results))
	}
	final, _ := json.Marshal(got.Results[6]["state"])
	if !bytes.Contains(final, []byte(`"pageStatus":"completed"`)) {
		t.Fatalf("retry did not complete: %s", final)
	}
	if !bytes.Contains(final, []byte(`"status":"r2"`)) && !bytes.Contains(final, []byte(`"currentRequest":"r2"`)) {
		t.Fatalf("retry is not the current request: %s", final)
	}
	var replay struct {
		Identical bool `json:"identical"`
	}
	rj, _ := json.Marshal(got.Results[7]["replay"])
	if err := json.Unmarshal(rj, &replay); err != nil {
		t.Fatal(err)
	}
	if !replay.Identical {
		t.Fatalf("replay diverged: %s", rj)
	}
}

func envWithGoCache() []string {
	env := os.Environ()
	cwd, _ := os.Getwd()
	env = append(env, "GOCACHE="+filepath.Join(cwd, "..", "..", ".gocache"))
	env = append(env, "GOPATH="+filepath.Join(cwd, "..", "..", ".gopath"))
	env = append(env, "GOTELEMETRY=off")
	env = append(env, "GOFLAGS=-mod=mod")
	return env
}
