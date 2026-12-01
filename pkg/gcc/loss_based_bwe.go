// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"math"
	"sync"
	"time"

	"github.com/pion/interceptor/internal/cc"
	"github.com/pion/logging"
)

const (
	// constants from
	// https://datatracker.ietf.org/doc/html/draft-ietf-rmcat-gcc-02#section-6

	increaseLossThreshold = 0.02
	increaseTimeThreshold = 200 * time.Millisecond
	increaseFactor        = 1.05

	decreaseLossThreshold = 0.1
	decreaseTimeThreshold = 200 * time.Millisecond
)

// LossStats contains internal statistics of the loss based controller.
type LossStats struct {
	TargetBitrate int
	AverageLoss   float64
}

type lossBasedBandwidthEstimator struct {
	lock           sync.Mutex
	maxBitrate     int
	minBitrate     int
	bitrate        int
	averageLoss    float64
	lastLossUpdate time.Time
	lastIncrease   time.Time
	lastDecrease   time.Time
	nowFn          func() time.Time
	log            logging.LeveledLogger
}

func newLossBasedBWE(
	initialBitrate int, nowFn func() time.Time, loggerFactory logging.LoggerFactory,
) *lossBasedBandwidthEstimator {
	return &lossBasedBandwidthEstimator{
		lock:           sync.Mutex{},
		maxBitrate:     100_000_000, // 100 mbit
		minBitrate:     100_000,     // 100 kbit
		bitrate:        initialBitrate,
		averageLoss:    0,
		lastLossUpdate: time.Time{},
		lastIncrease:   time.Time{},
		lastDecrease:   time.Time{},
		nowFn:          nowFn,
		log:            loggerFactory.NewLogger("gcc_loss_controller"),
	}
}

func (e *lossBasedBandwidthEstimator) getEstimate(wantedRate int) LossStats {
	e.lock.Lock()
	defer e.lock.Unlock()

	if e.bitrate <= 0 {
		e.bitrate = clampInt(wantedRate, e.minBitrate, e.maxBitrate)
	}
	e.bitrate = min(wantedRate, e.bitrate)

	return LossStats{
		TargetBitrate: e.bitrate,
		AverageLoss:   e.averageLoss,
	}
}

// updateLossEstimate folds fresh loss samples into the estimate. The input is
// pre-filtered by the feedback sample tracker: every successfully sent packet
// appears here at most once, either as its first loss observation or as its
// first received observation. Samples produced in an application-limited phase
// can hold or lower the target but never raise it; loss-driven decreases are
// always executed.
func (e *lossBasedBandwidthEstimator) updateLossEstimate(results []cc.Acknowledgment) {
	if len(results) == 0 {
		return
	}

	packetsLost := 0
	for _, p := range results {
		if p.Arrival.IsZero() {
			packetsLost++
		}
	}

	e.lock.Lock()
	defer e.lock.Unlock()

	now := e.nowFn()
	lossRatio := float64(packetsLost) / float64(len(results))
	e.averageLoss = e.average(now.Sub(e.lastLossUpdate), e.averageLoss, lossRatio)
	e.lastLossUpdate = now

	increaseLoss := math.Max(e.averageLoss, lossRatio)
	decreaseLoss := math.Min(e.averageLoss, lossRatio)

	if increaseLoss < increaseLossThreshold && now.Sub(e.lastIncrease) > increaseTimeThreshold {
		if allApplicationLimited(results) {
			// Application-limited samples are not evidence of headroom: keep
			// the target instead of increasing. Loss-driven decreases below are
			// still executed.
			e.log.Infof(
				"loss controller holding in application-limited phase; averageLoss: %v, lossRatio: %v",
				e.averageLoss, lossRatio,
			)
		} else {
			e.log.Infof(
				"loss controller increasing; averageLoss: %v, decreaseLoss: %v, increaseLoss: %v",
				e.averageLoss, decreaseLoss, increaseLoss,
			)
			e.lastIncrease = now
			e.bitrate = clampInt(int(increaseFactor*float64(e.bitrate)), e.minBitrate, e.maxBitrate)
		}
	} else if decreaseLoss > decreaseLossThreshold && now.Sub(e.lastDecrease) > decreaseTimeThreshold {
		e.log.Infof(
			"loss controller decreasing; averageLoss: %v, decreaseLoss: %v, increaseLoss: %v",
			e.averageLoss, decreaseLoss, increaseLoss,
		)
		e.lastDecrease = now
		e.bitrate = clampInt(int(float64(e.bitrate)*(1-0.5*decreaseLoss)), e.minBitrate, e.maxBitrate)
	}
}

func (e *lossBasedBandwidthEstimator) average(delta time.Duration, prev, sample float64) float64 {
	return sample + math.Exp(-float64(delta.Milliseconds())/200.0)*(prev-sample)
}

// allApplicationLimited reports whether every sample of a feedback batch was
// sent in an application-limited phase. Mixed batches keep their individual
// attribution; only batches made entirely of limited samples are denied the
// increase, so a single normal sample is enough to allow normal growth.
func allApplicationLimited(results []cc.Acknowledgment) bool {
	for _, p := range results {
		if !p.ApplicationLimited {
			return false
		}
	}

	return true
}
