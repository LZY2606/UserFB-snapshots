// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package stats

import (
	"math"
	"time"
)

// rtpJitter implements the arrival-interval jitter calculation from
// RFC 3550 section 6.4.1 / appendix A.8.
//
// For each pair of consecutively received packets it computes the difference
// of the arrival and RTP-timestamp intervals, expressed in RTP clock units:
//
//	D = (R_j - R_i) - (S_j - S_i)
//
// and feeds the absolute value into the RFC exponential moving average:
//
//	J = J + (|D| - J) / 16.
//
// The EWMA state is kept in RTP clock units; the value reported through
// Stats.Jitter is ewmaUnits / clockRate seconds.
//
// The RTP timestamp delta is taken as the signed 32-bit difference of the
// two raw timestamp values, matching the RFC reference implementation. This
// makes both 32-bit timestamp wraparound and out-of-order delivery behave
// correctly without tracking a separate unwrapped timestamp.
type rtpJitter struct {
	havePrevious  bool
	lastArrival   time.Time
	lastTimestamp uint32

	// ewmaUnits is the smoothed |D| in RTP clock units.
	ewmaUnits float64
}

// observe incorporates one received packet and returns the current smoothed
// jitter in seconds. The first packet only establishes the reference point
// and reports zero.
func (j *rtpJitter) observe(arrival time.Time, timestamp uint32, clockRate float64) float64 {
	if !j.havePrevious {
		j.havePrevious = true
		j.lastArrival = arrival
		j.lastTimestamp = timestamp

		return 0
	}

	// Arrival interval in RTP clock units. time.Time keeps nanosecond
	// resolution; converting the integer nanosecond delta avoids an extra
	// float rounding step when scaling by the clock rate.
	arrivalDeltaUnits := float64(arrival.Sub(j.lastArrival).Nanoseconds()) * clockRate / float64(time.Second)

	// Modular uint32 subtraction followed by an int32 conversion yields the
	// signed timestamp delta across a 32-bit wrap and for reordered packets.
	timestampDeltaUnits := float64(int32(timestamp - j.lastTimestamp))

	d := arrivalDeltaUnits - timestampDeltaUnits
	j.ewmaUnits += (math.Abs(d) - j.ewmaUnits) / 16.0

	j.lastArrival = arrival
	j.lastTimestamp = timestamp

	if clockRate > 0 {
		return j.ewmaUnits / clockRate
	}

	return 0
}
