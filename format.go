// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"strconv"
	"sync"
)

// lineBufPool reuses the scratch buffers used while building the wire lines
// emitted by the statsite and statsd sinks.
var lineBufPool = sync.Pool{
	New: func() any {
		b := make([]byte, 0, 256)
		return &b
	},
}

// appendMetricFloat appends v as a fixed-point decimal. It never emits
// scientific notation, and it uses the shortest representation that parses
// back to exactly v.
//
// When the shortest representation needs at most six fractional digits, the
// legacy six-decimal %f layout round-trips as well, so that exact layout is
// reproduced to keep existing output byte-identical. When six decimals would
// lose information (for example sub-microsecond values expressed in seconds),
// the shortest round-tripping representation is emitted instead.
func appendMetricFloat(dst []byte, v float64) []byte {
	short := strconv.AppendFloat(dst, v, 'f', -1, 64)
	if fractionDigits(short[len(dst):]) <= 6 {
		return strconv.AppendFloat(dst, v, 'f', 6, 64)
	}
	return short
}

// fractionDigits returns the number of digits following the decimal point of
// a fixed-point (non-exponential) numeric representation.
func fractionDigits(b []byte) int {
	dot := -1
	for i, c := range b {
		if c == '.' {
			dot = i
			break
		}
	}
	if dot < 0 {
		return 0
	}
	return len(b) - dot - 1
}

// appendFlatKey appends the flattened statsite/statsd metric key: the key
// parts joined by '.', followed by each label value, with ':' and ' ' mapped
// to '_'. The input slices are only read, never modified.
func appendFlatKey(dst []byte, parts []string, labels []Label) []byte {
	first := true
	for _, p := range parts {
		if !first {
			dst = append(dst, '.')
		}
		first = false
		dst = appendSanitized(dst, p)
	}
	for _, label := range labels {
		dst = append(dst, '.')
		dst = appendSanitized(dst, label.Value)
	}
	return dst
}

func appendSanitized(dst []byte, s string) []byte {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c == ':' || c == ' ' {
			c = '_'
		}
		dst = append(dst, c)
	}
	return dst
}

// buildMetricLine assembles a full statsite/statsd line
// ("key[.label...]:value|type\n") into a pooled scratch buffer and returns it
// as a string. The returned string owns its memory, so the scratch buffer can
// be reused immediately. Neither the key parts nor the label slices are
// modified.
func buildMetricLine(parts []string, labels []Label, val float64, typ string) string {
	bp := lineBufPool.Get().(*[]byte)
	b := (*bp)[:0]
	b = appendFlatKey(b, parts, labels)
	b = append(b, ':')
	b = appendMetricFloat(b, val)
	b = append(b, '|')
	b = append(b, typ...)
	b = append(b, '\n')
	line := string(b)
	*bp = b
	lineBufPool.Put(bp)
	return line
}
