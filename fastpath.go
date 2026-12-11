// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"math"
	"strconv"
	"unsafe"
)

// fastMetricSink is implemented by the sinks shipped with this package. It
// lets Metrics hand over the caller's key and labels (plus the host/service
// label values it would otherwise append) without building an intermediate
// combined label slice, so the per-call allocation budget stays small. It is
// an internal optimization only; the exported MetricSink interface is
// unchanged.
type fastMetricSink interface {
	setGaugeFast(key []string, val float32, labels []Label, host, service string)
	incrCounterFast(key []string, val float32, labels []Label, host, service string)
	addSampleFast(key []string, val float32, labels []Label, host, service string)
}

// appendMetricFloat appends a plain decimal (never scientific notation)
// rendering of f. If the historical fixed-point "%.6f" rendering parses back
// to f exactly, that rendering is kept so existing output is byte-for-byte
// unchanged; otherwise the shortest fixed-point rendering that round-trips is
// used. Parsing the result with the same bitSize therefore yields f exactly.
func appendMetricFloat(dst []byte, f float64, bitSize int) []byte {
	if math.IsNaN(f) {
		return append(dst, "NaN"...)
	}
	if math.IsInf(f, 1) {
		return append(dst, "+Inf"...)
	}
	if math.IsInf(f, -1) {
		return append(dst, "-Inf"...)
	}

	start := len(dst)
	dst = strconv.AppendFloat(dst, f, 'f', 6, bitSize)
	if fixedPointRoundTrips(dst[start:], f, bitSize) {
		return dst
	}
	return strconv.AppendFloat(dst[:start], f, 'f', -1, bitSize)
}

// fixedPointRoundTrips reports whether the decimal text in b parses back to f
// with the requested precision (and sign, so that -0 stays distinguishable).
func fixedPointRoundTrips(b []byte, f float64, bitSize int) bool {
	if len(b) == 0 {
		return false
	}
	// The bytes are only read for the duration of the call, so borrowing them
	// as a string avoids a per-sample allocation on the exporter hot path.
	s := unsafe.String(&b[0], len(b))
	got, err := strconv.ParseFloat(s, bitSize)
	if err != nil {
		return false
	}
	return got == f && math.Signbit(got) == math.Signbit(f)
}

// copyLabels returns a copy of labels whose backing array is owned by the
// caller. It is used wherever a sink retains labels, so that a caller reusing
// or mutating its own slice cannot alter what was already recorded.
func copyLabels(labels []Label) []Label {
	if labels == nil {
		return nil
	}
	out := make([]Label, len(labels))
	copy(out, labels)
	return out
}

// combinedLabels returns a fresh label slice containing labels followed by
// the host and service labels (when non-empty), without touching the caller's
// slice.
func combinedLabels(labels []Label, host, service string) []Label {
	n := len(labels)
	if host != "" {
		n++
	}
	if service != "" {
		n++
	}
	if n == 0 {
		return nil
	}
	out := make([]Label, 0, n)
	out = append(out, labels...)
	if host != "" {
		out = append(out, Label{"host", host})
	}
	if service != "" {
		out = append(out, Label{"service", service})
	}
	return out
}

// appendMetricName appends the flattened metric name for key followed by its
// labels to dst. Key parts are joined with '.', each label is appended as
// ";Name=Value", and spaces become underscores, matching
// InmemSink.flattenKeyLabels. host and service, when non-empty, are appended
// as labels after the caller-supplied ones.
func appendMetricName(dst []byte, key []string, labels []Label, host, service string) []byte {
	for i, part := range key {
		if i > 0 {
			dst = append(dst, '.')
		}
		dst = appendReplacingSpaces(dst, part)
	}
	for _, label := range labels {
		dst = append(dst, ';')
		dst = appendReplacingSpaces(dst, label.Name)
		dst = append(dst, '=')
		dst = appendReplacingSpaces(dst, label.Value)
	}
	if host != "" {
		dst = append(dst, ';')
		dst = append(dst, "host="...)
		dst = appendReplacingSpaces(dst, host)
	}
	if service != "" {
		dst = append(dst, ';')
		dst = append(dst, "service="...)
		dst = appendReplacingSpaces(dst, service)
	}
	return dst
}

// metricNameKeyLen returns the length of the key-only prefix of
// appendMetricName's output (everything before the first label).
func metricNameKeyLen(key []string) int {
	if len(key) == 0 {
		return 0
	}
	n := len(key) - 1 // separators
	for _, part := range key {
		n += len(part)
	}
	return n
}

func appendReplacingSpaces(dst []byte, s string) []byte {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c == ' ' {
			c = '_'
		}
		dst = append(dst, c)
	}
	return dst
}

// unsafeString returns a string sharing b's storage. The result must not
// outlive b or be retained; it is used for transient map lookups only.
func unsafeString(b []byte) string {
	if len(b) == 0 {
		return ""
	}
	return unsafe.String(&b[0], len(b))
}
