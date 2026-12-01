// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"fmt"
	"time"

	"github.com/pion/interceptor/internal/cc"
)

type arrivalGroup struct {
	departure time.Time
	arrival   time.Time
	// phase/applicationLimited identify the send phase of every packet in the
	// group. A group never spans a phase boundary: the accumulator closes the
	// current group instead of mixing phases.
	phase              uint64
	applicationLimited bool
}

func newArrivalGroup(a cc.Acknowledgment) arrivalGroup {
	return arrivalGroup{
		departure:          a.Departure,
		arrival:            a.Arrival,
		phase:              a.Phase,
		applicationLimited: a.ApplicationLimited,
	}
}

func (g *arrivalGroup) add(a cc.Acknowledgment) {
	g.arrival = a.Arrival
}

func (g arrivalGroup) String() string {
	s := "ARRIVALGROUP:\n"
	s += fmt.Sprintf("\tARRIVAL:\t%v\n", int64(float64(g.arrival.UnixNano())/1e+6))
	s += fmt.Sprintf("\tDEPARTURE:\t%v\n", int64(float64(g.departure.UnixNano())/1e+6))
	s += fmt.Sprintf("\tPHASE:\t\t%v (limited=%v)\n", g.phase, g.applicationLimited)

	return s
}
