// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

//go:build race

package metrics

// raceEnabled reports that the binary is built with the race detector. Its
// instrumentation adds allocations of its own, so strict per-call allocation
// budgets are only enforced in non-race builds.
const raceEnabled = true
