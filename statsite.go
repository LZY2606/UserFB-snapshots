// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"bufio"
	"log"
	"net"
	"net/url"
	"strings"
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
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|g\n"...)
	s.pushMetric(string(line))
}

func (s *StatsiteSink) SetGaugeWithLabels(key []string, val float32, labels []Label) {
	s.setGaugeFast(key, val, labels, "", "")
}

func (s *StatsiteSink) setGaugeFast(key []string, val float32, labels []Label, host, service string) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKeyLabels(line, key, labels, host, service)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|g\n"...)
	s.pushMetric(string(line))
}

func (s *StatsiteSink) SetPrecisionGauge(key []string, val float64) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, val, 64)
	line = append(line, "|g\n"...)
	s.pushMetric(string(line))
}

func (s *StatsiteSink) SetPrecisionGaugeWithLabels(key []string, val float64, labels []Label) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKeyLabels(line, key, labels, "", "")
	line = append(line, ':')
	line = appendMetricFloat(line, val, 64)
	line = append(line, "|g\n"...)
	s.pushMetric(string(line))
}

func (s *StatsiteSink) EmitKey(key []string, val float32) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|kv\n"...)
	s.pushMetric(string(line))
}

func (s *StatsiteSink) IncrCounter(key []string, val float32) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|c\n"...)
	s.pushMetric(string(line))
}

func (s *StatsiteSink) IncrCounterWithLabels(key []string, val float32, labels []Label) {
	s.incrCounterFast(key, val, labels, "", "")
}

func (s *StatsiteSink) incrCounterFast(key []string, val float32, labels []Label, host, service string) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKeyLabels(line, key, labels, host, service)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|c\n"...)
	s.pushMetric(string(line))
}

func (s *StatsiteSink) AddSample(key []string, val float32) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|ms\n"...)
	s.pushMetric(string(line))
}

func (s *StatsiteSink) AddSampleWithLabels(key []string, val float32, labels []Label) {
	s.addSampleFast(key, val, labels, "", "")
}

func (s *StatsiteSink) addSampleFast(key []string, val float32, labels []Label, host, service string) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKeyLabels(line, key, labels, host, service)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|ms\n"...)
	s.pushMetric(string(line))
}

// Flattens the key for formatting, removes spaces
func (s *StatsiteSink) flattenKey(parts []string) string {
	joined := strings.Join(parts, ".")
	return strings.Map(func(r rune) rune {
		switch r {
		case ':':
			fallthrough
		case ' ':
			return '_'
		default:
			return r
		}
	}, joined)
}

// Flattens the key along with labels for formatting, removes spaces
func (s *StatsiteSink) flattenKeyLabels(parts []string, labels []Label) string {
	if len(labels) == 0 {
		return s.flattenKey(parts)
	}
	all := make([]string, 0, len(parts)+len(labels))
	all = append(all, parts...)
	for _, label := range labels {
		all = append(all, label.Value)
	}
	return s.flattenKey(all)
}

// appendKey appends the flattened key (parts joined with '.') to dst.
func (s *StatsiteSink) appendKey(dst []byte, parts []string) []byte {
	for i, part := range parts {
		if i > 0 {
			dst = append(dst, '.')
		}
		dst = appendStatKeyPart(dst, part)
	}
	return dst
}

// appendKeyLabels appends the key followed by each label value, matching
// flattenKeyLabels, plus the host/service label values that Metrics would
// otherwise have appended to labels. The caller's key slice is never modified.
func (s *StatsiteSink) appendKeyLabels(dst []byte, parts []string, labels []Label, host, service string) []byte {
	for i, part := range parts {
		if i > 0 {
			dst = append(dst, '.')
		}
		dst = appendStatKeyPart(dst, part)
	}
	for _, label := range labels {
		dst = append(dst, '.')
		dst = appendStatKeyPart(dst, label.Value)
	}
	if host != "" {
		dst = append(dst, '.')
		dst = appendStatKeyPart(dst, host)
	}
	if service != "" {
		dst = append(dst, '.')
		dst = appendStatKeyPart(dst, service)
	}
	return dst
}

// appendStatKeyPart appends a key component, replacing ':' and ' ' with '_'.
func appendStatKeyPart(dst []byte, part string) []byte {
	for i := 0; i < len(part); i++ {
		c := part[i]
		if c == ':' || c == ' ' {
			c = '_'
		}
		dst = append(dst, c)
	}
	return dst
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
