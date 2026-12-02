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

package vexscope

import "time"

// timestampLayouts are the timestamp shapes accepted from VEX
// analysis.lastUpdated values. CycloneDX typically emits RFC 3339
// timestamps (optionally with fractional seconds and a trailing Z).
var timestampLayouts = []string{
	time.RFC3339Nano,
	time.RFC3339,
	"2006-01-02T15:04:05.000Z07:00",
	"2006-01-02T15:04:05Z07:00",
	"2006-01-02T15:04:05",
	"2006-01-02",
}

// parseTimestamp parses a VEX timestamp. It returns false when the value is
// empty or cannot be interpreted as a timestamp. The audit never queries any
// external time source; all comparisons use the host-supplied fixed audit time.
func parseTimestamp(value string) (time.Time, bool) {
	for _, layout := range timestampLayouts {
		if parsed, err := time.Parse(layout, value); err == nil {
			return parsed, true
		}
	}
	return time.Time{}, false
}

// inWindow reports whether t lies within the inclusive interval
// [windowStart, auditTime]. Both endpoints count as valid.
func inWindow(t, windowStart, auditTime time.Time) bool {
	return !t.Before(windowStart) && !t.After(auditTime)
}
