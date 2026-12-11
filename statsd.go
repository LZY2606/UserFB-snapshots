// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"bytes"
	"log"
	"net"
	"net/url"
	"strings"
	"time"
)

const (
	// statsdMaxLen is the maximum size of a packet
	// to send to statsd
	statsdMaxLen = 1400
)

// SinkLogger is a minimal structured logging interface that sink implementations
// use to emit operational error messages. It is satisfied by hclog.Logger and
// any other structured logger that provides Warn and Error methods with
// key/value pair arguments.
type SinkLogger interface {
	Warn(msg string, args ...any)
	Error(msg string, args ...any)
}

// StatsdSink provides a MetricSink that can be used
// with a statsite or statsd metrics server. It uses
// only UDP packets, while StatsiteSink uses TCP.
type StatsdSink struct {
	addr        string
	metricQueue chan string
	logger      SinkLogger
}

// NewStatsdSinkFromURL creates an StatsdSink from a URL. It is used
// (and tested) from NewMetricSinkFromURL.
func NewStatsdSinkFromURL(u *url.URL) (MetricSink, error) {
	return NewStatsdSink(u.Host)
}

// NewStatsdSink is used to create a new StatsdSink
func NewStatsdSink(addr string) (*StatsdSink, error) {
	s := &StatsdSink{
		addr:        addr,
		metricQueue: make(chan string, 4096),
	}
	go s.flushMetrics()
	return s, nil
}

// NewStatsdSinkWithLogger is used to create a new StatsdSink with a SinkLogger.
// The logger is set before the background flush goroutine starts, ensuring all
// operational errors are routed through it from the first connection attempt.
func NewStatsdSinkWithLogger(addr string, logger SinkLogger) (*StatsdSink, error) {
	s := &StatsdSink{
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
func (s *StatsdSink) SetLogger(logger SinkLogger) {
	s.logger = logger
}

// logWarn emits a warning through the configured SinkLogger when one is set,
// falling back to stdlib log.Printf otherwise.
func (s *StatsdSink) logWarn(msg string, err error) {
	if s.logger != nil {
		s.logger.Warn(msg, "error", err)
	} else {
		log.Printf("[WARN] %s Err: %s", msg, err)
	}
}

// logErr emits an error through the configured SinkLogger when one is set,
// falling back to stdlib log.Printf otherwise.
func (s *StatsdSink) logErr(msg string, err error) {
	if s.logger != nil {
		s.logger.Error(msg, "error", err)
	} else {
		log.Printf("[ERR] %s Err: %s", msg, err)
	}
}

// Close is used to stop flushing to statsd
func (s *StatsdSink) Shutdown() {
	close(s.metricQueue)
}

func (s *StatsdSink) SetGauge(key []string, val float32) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|g\n"...)
	s.pushMetric(string(line))
}

func (s *StatsdSink) SetGaugeWithLabels(key []string, val float32, labels []Label) {
	s.setGaugeFast(key, val, labels, "", "")
}

func (s *StatsdSink) setGaugeFast(key []string, val float32, labels []Label, host, service string) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKeyLabels(line, key, labels, host, service)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|g\n"...)
	s.pushMetric(string(line))
}

func (s *StatsdSink) SetPrecisionGauge(key []string, val float64) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, val, 64)
	line = append(line, "|g\n"...)
	s.pushMetric(string(line))
}

func (s *StatsdSink) SetPrecisionGaugeWithLabels(key []string, val float64, labels []Label) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKeyLabels(line, key, labels, "", "")
	line = append(line, ':')
	line = appendMetricFloat(line, val, 64)
	line = append(line, "|g\n"...)
	s.pushMetric(string(line))
}

func (s *StatsdSink) EmitKey(key []string, val float32) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|kv\n"...)
	s.pushMetric(string(line))
}

func (s *StatsdSink) IncrCounter(key []string, val float32) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|c\n"...)
	s.pushMetric(string(line))
}

func (s *StatsdSink) IncrCounterWithLabels(key []string, val float32, labels []Label) {
	s.incrCounterFast(key, val, labels, "", "")
}

func (s *StatsdSink) incrCounterFast(key []string, val float32, labels []Label, host, service string) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKeyLabels(line, key, labels, host, service)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|c\n"...)
	s.pushMetric(string(line))
}

func (s *StatsdSink) AddSample(key []string, val float32) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKey(line, key)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|ms\n"...)
	s.pushMetric(string(line))
}

func (s *StatsdSink) AddSampleWithLabels(key []string, val float32, labels []Label) {
	s.addSampleFast(key, val, labels, "", "")
}

func (s *StatsdSink) addSampleFast(key []string, val float32, labels []Label, host, service string) {
	var stack [256]byte
	line := stack[:0]
	line = s.appendKeyLabels(line, key, labels, host, service)
	line = append(line, ':')
	line = appendMetricFloat(line, float64(val), 32)
	line = append(line, "|ms\n"...)
	s.pushMetric(string(line))
}

// Flattens the key for formatting, removes spaces
func (s *StatsdSink) flattenKey(parts []string) string {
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
func (s *StatsdSink) flattenKeyLabels(parts []string, labels []Label) string {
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
func (s *StatsdSink) appendKey(dst []byte, parts []string) []byte {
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
func (s *StatsdSink) appendKeyLabels(dst []byte, parts []string, labels []Label, host, service string) []byte {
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

// Does a non-blocking push to the metrics queue
func (s *StatsdSink) pushMetric(m string) {
	select {
	case s.metricQueue <- m:
	default:
	}
}

// Flushes metrics
func (s *StatsdSink) flushMetrics() {
	var sock net.Conn
	var err error
	var wait <-chan time.Time
	ticker := time.NewTicker(flushInterval)
	defer ticker.Stop()

CONNECT:
	// Create a buffer
	buf := bytes.NewBuffer(nil)

	// Attempt to connect
	sock, err = net.Dial("udp", s.addr)
	if err != nil {
		s.logErr("Error connecting to statsd!", err)
		goto WAIT
	}

	for {
		select {
		case metric, ok := <-s.metricQueue:
			// Get a metric from the queue
			if !ok {
				goto QUIT
			}

			// Check if this would overflow the packet size
			if len(metric)+buf.Len() > statsdMaxLen {
				_, err := sock.Write(buf.Bytes())
				buf.Reset()
				if err != nil {
					s.logErr("Error writing to statsd!", err)
					goto WAIT
				}
			}

			// Append to the buffer
			buf.WriteString(metric)

		case <-ticker.C:
			if buf.Len() == 0 {
				continue
			}

			_, err := sock.Write(buf.Bytes())
			buf.Reset()
			if err != nil {
				s.logErr("Error flushing to statsd!", err)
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
