// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"time"

	"github.com/pion/interceptor/internal/cc"
)

type arrivalGroupAccumulator struct {
	interDepartureThreshold          time.Duration
	interArrivalThreshold            time.Duration
	interGroupDelayVariationTreshold time.Duration
}

func newArrivalGroupAccumulator() *arrivalGroupAccumulator {
	return &arrivalGroupAccumulator{
		interDepartureThreshold:          5 * time.Millisecond,
		interArrivalThreshold:            5 * time.Millisecond,
		interGroupDelayVariationTreshold: 0,
	}
}

func (a *arrivalGroupAccumulator) run(in <-chan []cc.Acknowledgment, agWriter func(arrivalGroup)) {
	init := false
	group := arrivalGroup{}
	for acks := range in {
		init, group = a.process(acks, init, group, agWriter)
	}
}

// process folds one feedback batch into the open arrival group. It is split out
// of run so the delay controller can signal completion of a whole batch once
// every acknowledgment in it has been handled, which tests use as an explicit
// barrier instead of guessing goroutine progress with sleeps.
func (a *arrivalGroupAccumulator) process(
	acks []cc.Acknowledgment, init bool, group arrivalGroup, agWriter func(arrivalGroup),
) (bool, arrivalGroup) {
	for _, next := range acks {
		if !init {
			group = newArrivalGroup(next)
			init = true

			continue
		}
		if next.Arrival.Before(group.arrival) {
			// ignore out of order arrivals
			continue
		}
		if next.Phase != group.phase {
			// Never compute an inter-arrival delta across an application
			// phase boundary. The already-started packet keeps its original
			// phase: flushing here uses the group's own attribution, and the
			// new packet opens a group tagged with its phase.
			agWriter(group)
			group = newArrivalGroup(next)

			continue
		}
		if next.Departure.After(group.departure) {
			// A sequence of packets which are sent within a burst_time interval
			// constitute a group.
			if interDepartureTimePkt(group, next) <= a.interDepartureThreshold {
				group.add(next)

				continue
			}

			// A Packet which has an inter-arrival time less than burst_time and
			// an inter-group delay variation d(i) less than 0 is considered
			// being part of the current group of packets.
			if interArrivalTimePkt(group, next) <= a.interArrivalThreshold &&
				interGroupDelayVariationPkt(group, next) < a.interGroupDelayVariationTreshold {
				group.add(next)

				continue
			}

			agWriter(group)
			group = newArrivalGroup(next)
		}
	}

	return init, group
}

func interArrivalTimePkt(group arrivalGroup, ack cc.Acknowledgment) time.Duration {
	return ack.Arrival.Sub(group.arrival)
}

func interDepartureTimePkt(group arrivalGroup, ack cc.Acknowledgment) time.Duration {
	return ack.Departure.Sub(group.departure)
}

func interGroupDelayVariationPkt(group arrivalGroup, ack cc.Acknowledgment) time.Duration {
	return ack.Arrival.Sub(group.arrival) - ack.Departure.Sub(group.departure)
}
