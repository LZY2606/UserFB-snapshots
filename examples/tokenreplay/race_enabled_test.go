//go:build race

package main

// raceDetectorEnabled reports whether the test binary was built with the
// race detector. Allocation-count thresholds are not meaningful under -race
// because the instrumented runtime reports additional allocations.
const raceDetectorEnabled = true
