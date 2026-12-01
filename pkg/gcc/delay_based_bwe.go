// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"sync"
	"time"

	"github.com/pion/interceptor/internal/cc"
	"github.com/pion/logging"
)

// DelayStats contains some internal statistics of the delay based congestion
// controller.
type DelayStats struct {
	Measurement      time.Duration
	Estimate         time.Duration
	Threshold        time.Duration
	LastReceiveDelta time.Duration

	Usage         usage
	State         state
	TargetBitrate int

	// Phase and ApplicationLimited attribute the control update to the send
	// phase of the samples that produced it. They are preserved through the
	// asynchronous delay pipeline so stale, queued updates are not relabeled by
	// the current application-limited switch.
	Phase              uint64
	ApplicationLimited bool
}

type now func() time.Time

// feedbackPipelineDepth buffers this many batches before the pipelines block.
// It keeps short feedback bursts from stalling WriteRTCP and lets a batch rest
// in a pipeline while the application toggles phases.
const feedbackPipelineDepth = 128

type delayController struct {
	ackPipe     chan<- []cc.Acknowledgment
	ackRatePipe chan<- []cc.Acknowledgment

	*arrivalGroupAccumulator
	*rateController

	onUpdateCallback func(DelayStats)

	wg sync.WaitGroup
	// barrier is incremented once per pipeline per submitted feedback batch and
	// decremented after the batch is consumed. waitForFeedback therefore drains
	// every batch already enqueued, giving callers an explicit barrier without
	// per-packet allocations or sleeps.
	barrier sync.WaitGroup

	log logging.LeveledLogger
}

type delayControllerConfig struct {
	nowFn          now
	initialBitrate int
	minBitrate     int
	maxBitrate     int
}

func newDelayController(delayConfig delayControllerConfig, loggerFactory logging.LoggerFactory) *delayController {
	ackPipe := make(chan []cc.Acknowledgment, feedbackPipelineDepth)
	ackRatePipe := make(chan []cc.Acknowledgment, feedbackPipelineDepth)

	delayController := &delayController{
		ackPipe:                 ackPipe,
		ackRatePipe:             ackRatePipe,
		arrivalGroupAccumulator: nil,
		rateController:          nil,
		onUpdateCallback:        nil,
		wg:                      sync.WaitGroup{},
		log:                     loggerFactory.NewLogger("gcc_delay_controller"),
	}

	rateController := newRateController(
		delayConfig.nowFn, delayConfig.initialBitrate, delayConfig.minBitrate, delayConfig.maxBitrate,
		func(ds DelayStats) {
			delayController.log.Infof("delaystats: %v", ds)
			if delayController.onUpdateCallback != nil {
				delayController.onUpdateCallback(ds)
			}
		},
	)
	delayController.rateController = rateController
	overuseDetector := newOveruseDetector(newAdaptiveThreshold(), 10*time.Millisecond, rateController.onDelayStats)
	slopeEstimator := newSlopeEstimator(newKalman(), overuseDetector.onDelayStats)
	arrivalGroupAccumulator := newArrivalGroupAccumulator()

	rc := newRateCalculator(500 * time.Millisecond)

	delayController.wg.Add(2)
	go func() {
		defer delayController.wg.Done()
		init := false
		group := arrivalGroup{}
		for acks := range ackPipe {
			init, group = arrivalGroupAccumulator.process(
				acks, init, group, slopeEstimator.onArrivalGroup,
			)
			delayController.barrier.Done()
		}
	}()
	go func() {
		defer delayController.wg.Done()
		history := rateHistory{}
		init := false
		for acks := range ackRatePipe {
			init, history = rc.processBatch(acks, history, init, rateController.onReceivedRate)
			delayController.barrier.Done()
		}
	}()

	return delayController
}

func (d *delayController) onUpdate(f func(DelayStats)) {
	d.onUpdateCallback = f
}

func (d *delayController) updateDelayEstimate(acks []cc.Acknowledgment) {
	// One completion is expected from each of the two pipelines.
	d.barrier.Add(2)
	d.ackPipe <- acks
	d.ackRatePipe <- acks
}

// waitForFeedback blocks until both delay pipelines have consumed every
// feedback batch already enqueued. It is the explicit barrier used after
// feeding feedback; it never relies on sleeping to guess goroutine progress.
func (d *delayController) waitForFeedback() {
	d.barrier.Wait()
}

func (d *delayController) Close() error {
	defer d.wg.Wait()

	close(d.ackPipe)
	close(d.ackRatePipe)

	return nil
}
