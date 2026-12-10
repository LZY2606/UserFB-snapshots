// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"bufio"
	"log"
	"net"
	"net/url"
	"time"
)

const (
	// We force flush the statsite metrics after this period of
	// inactivity. Prevents stats from getting stuck in a buffer
	// forever.
	flushInterval = 100 * time.Millisecond
)

// NewStatsiteSinkFromURL creates an StatsiteSink from a URL. It is used
// (and tested) from NewMetricSinkFromURL.
func NewStatsiteSinkFromURL(u *url.URL) (MetricSink, error) {
	return NewStatsiteSink(u.Host)
}

// StatsiteSink provides a MetricSink that can be used with a
// statsite metrics server
type StatsiteSink struct {
	addr        string
	metricQueue chan string
	logger      SinkLogger
}

// NewStatsiteSink is used to create a new StatsiteSink
func NewStatsiteSink(addr string) (*StatsiteSink, error) {
	s := &StatsiteSink{
		addr:        addr,
		metricQueue: make(chan string, 4096),
	}
	go s.flushMetrics()
	return s, nil
}

// NewStatsiteSinkWithLogger is used to create a new StatsiteSink with a SinkLogger.
// The logger is set before the background flush goroutine starts, ensuring all
// operational errors are routed through it from the first connection attempt.
func NewStatsiteSinkWithLogger(addr string, logger SinkLogger) (*StatsiteSink, error) {
	s := &StatsiteSink{
		addr:        addr,
		metricQueue: make(chan string, 4096),
		logger:      logger,
	}
	go s.flushMetrics()
	return s, nil
}

// SetLogger assigns a SinkLogger to the sink. When set, operational errors
// such as connection failures and flush errors are emitted through the provided
// logger instead of the stdlib log package, allowing callers to control the
// log format and destination.
func (s *StatsiteSink) SetLogger(logger SinkLogger) {
	s.logger = logger
}

// logWarn emits a warning through the configured SinkLogger when one is set,
// falling back to stdlib log.Printf otherwise.
func (s *StatsiteSink) logWarn(msg string, err error) {
	if s.logger != nil {
		s.logger.Warn(msg, "error", err)
	} else {
		log.Printf("[WARN] %s Err: %s", msg, err)
	}
}

// logErr emits an error through the configured SinkLogger when one is set,
// falling back to stdlib log.Printf otherwise.
func (s *StatsiteSink) logErr(msg string, err error) {
	if s.logger != nil {
		s.logger.Error(msg, "error", err)
	} else {
		log.Printf("[ERR] %s Err: %s", msg, err)
	}
}

// Close is used to stop flushing to statsite
func (s *StatsiteSink) Shutdown() {
	close(s.metricQueue)
}

func (s *StatsiteSink) SetGauge(key []string, val float32) {
	s.pushMetric(buildMetricLine(key, nil, float64(val), "g"))
}

func (s *StatsiteSink) SetGaugeWithLabels(key []string, val float32, labels []Label) {
	s.pushMetric(buildMetricLine(key, labels, float64(val), "g"))
}

func (s *StatsiteSink) SetPrecisionGauge(key []string, val float64) {
	s.pushMetric(buildMetricLine(key, nil, val, "g"))
}

func (s *StatsiteSink) SetPrecisionGaugeWithLabels(key []string, val float64, labels []Label) {
	s.pushMetric(buildMetricLine(key, labels, val, "g"))
}

func (s *StatsiteSink) EmitKey(key []string, val float32) {
	s.pushMetric(buildMetricLine(key, nil, float64(val), "kv"))
}

func (s *StatsiteSink) IncrCounter(key []string, val float32) {
	s.pushMetric(buildMetricLine(key, nil, float64(val), "c"))
}

func (s *StatsiteSink) IncrCounterWithLabels(key []string, val float32, labels []Label) {
	s.pushMetric(buildMetricLine(key, labels, float64(val), "c"))
}

func (s *StatsiteSink) AddSample(key []string, val float32) {
	s.pushMetric(buildMetricLine(key, nil, float64(val), "ms"))
}

func (s *StatsiteSink) AddSampleWithLabels(key []string, val float32, labels []Label) {
	s.pushMetric(buildMetricLine(key, labels, float64(val), "ms"))
}

// Flattens the key for formatting, removes spaces
func (s *StatsiteSink) flattenKey(parts []string) string {
	bp := lineBufPool.Get().(*[]byte)
	b := (*bp)[:0]
	b = appendFlatKey(b, parts, nil)
	out := string(b)
	*bp = b
	lineBufPool.Put(bp)
	return out
}

// Flattens the key along with labels for formatting, removes spaces. The input
// slices are only read, never modified.
func (s *StatsiteSink) flattenKeyLabels(parts []string, labels []Label) string {
	bp := lineBufPool.Get().(*[]byte)
	b := (*bp)[:0]
	b = appendFlatKey(b, parts, labels)
	out := string(b)
	*bp = b
	lineBufPool.Put(bp)
	return out
}

// Does a non-blocking push to the metrics queue
func (s *StatsiteSink) pushMetric(m string) {
	select {
	case s.metricQueue <- m:
	default:
	}
}

// Flushes metrics
func (s *StatsiteSink) flushMetrics() {
	var sock net.Conn
	var err error
	var wait <-chan time.Time
	var buffered *bufio.Writer
	ticker := time.NewTicker(flushInterval)
	defer ticker.Stop()

CONNECT:
	// Attempt to connect
	sock, err = net.Dial("tcp", s.addr)
	if err != nil {
		s.logErr("Error connecting to statsite!", err)
		goto WAIT
	}

	// Create a buffered writer
	buffered = bufio.NewWriter(sock)

	for {
		select {
		case metric, ok := <-s.metricQueue:
			// Get a metric from the queue
			if !ok {
				goto QUIT
			}

			// Try to send to statsite
			_, err := buffered.Write([]byte(metric))
			if err != nil {
				s.logErr("Error writing to statsite!", err)
				goto WAIT
			}
		case <-ticker.C:
			if err := buffered.Flush(); err != nil {
				s.logErr("Error flushing to statsite!", err)
				goto WAIT
			}
		}
	}

WAIT:
	// Wait for a while
	wait = time.After(time.Duration(5) * time.Second)
	for {
		select {
		// Dequeue the messages to avoid backlog
		case _, ok := <-s.metricQueue:
			if !ok {
				goto QUIT
			}
		case <-wait:
			goto CONNECT
		}
	}
QUIT:
	s.metricQueue = nil
}
