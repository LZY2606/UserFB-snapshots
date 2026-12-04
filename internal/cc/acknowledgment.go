// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package cc

import (
	"fmt"
	"time"

	"github.com/pion/rtcp"
)

// ApplicationPhase attributes a sent packet to the application-rate phase it
// belonged to when the underlying writer actually started. The phase is a
// snapshot taken before entering the writer and travels with the packet
// through feedback mapping and the congestion controllers, so feedback that
// arrives after a phase switch is never relabeled with the current switch
// state.
type ApplicationPhase struct {
	// Limited is true when the application reported it was restricting media
	// at the moment the packet was sent.
	Limited bool

	// Epoch is the monotonic generation of the application state. It starts at
	// zero for the default unrestricted phase and advances only when the
	// Limited value actually changes.
	Epoch uint64
}

// Equal reports whether two phases belong to the same phase generation.
func (p ApplicationPhase) Equal(other ApplicationPhase) bool {
	return p.Limited == other.Limited && p.Epoch == other.Epoch
}

// Acknowledgment holds information about a packet and if/when it has been
// sent/received.
type Acknowledgment struct {
	SequenceNumber uint16 // Either RTP SequenceNumber or TWCC
	SSRC           uint32
	Size           int
	Departure      time.Time
	Arrival        time.Time
	ECN            rtcp.ECN

	// Phase is the application-limited phase the packet was attributed to at
	// send time. It is carried through feedback mapping and control updates.
	Phase ApplicationPhase
}

func (a Acknowledgment) String() string {
	s := "ACK:\n"
	s += fmt.Sprintf("\tTWCC:\t%v\n", a.SequenceNumber)
	s += fmt.Sprintf("\tSIZE:\t%v\n", a.Size)
	s += fmt.Sprintf("\tDEPARTURE:\t%v\n", int64(float64(a.Departure.UnixNano())/1e+6))
	s += fmt.Sprintf("\tARRIVAL:\t%v\n", int64(float64(a.Arrival.UnixNano())/1e+6))

	return s
}
