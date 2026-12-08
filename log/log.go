// Package log is a minimal leveled logger compatible with the subset of the
// go-ethereum/log API used by the freezer. Output goes to stderr; set
// FREEZER_LOG=debug|info|warn|error|off to change the level (default warn).
package log

import (
	"fmt"
	"os"
	"strings"
	"sync"
)

const (
	lvlDebug = iota
	lvlInfo
	lvlWarn
	lvlError
	lvlOff
)

var (
	level = func() int {
		switch strings.ToLower(os.Getenv("FREEZER_LOG")) {
		case "debug":
			return lvlDebug
		case "info":
			return lvlInfo
		case "error":
			return lvlError
		case "off":
			return lvlOff
		}
		return lvlWarn
	}()
	mu sync.Mutex
)

// Logger writes key/value pairs with a fixed context.
type Logger interface {
	Debug(msg string, ctx ...interface{})
	Info(msg string, ctx ...interface{})
	Warn(msg string, ctx ...interface{})
	Error(msg string, ctx ...interface{})
}

type logger struct{ ctx []interface{} }

// New returns a logger carrying the given context.
func New(ctx ...interface{}) Logger { return &logger{ctx: ctx} }

func (l *logger) Debug(msg string, ctx ...interface{}) { write(lvlDebug, "DEBUG", msg, l.ctx, ctx) }
func (l *logger) Info(msg string, ctx ...interface{})  { write(lvlInfo, "INFO ", msg, l.ctx, ctx) }
func (l *logger) Warn(msg string, ctx ...interface{})  { write(lvlWarn, "WARN ", msg, l.ctx, ctx) }
func (l *logger) Error(msg string, ctx ...interface{}) { write(lvlError, "ERROR", msg, l.ctx, ctx) }

var root = &logger{}

func Debug(msg string, ctx ...interface{}) { root.Debug(msg, ctx...) }
func Info(msg string, ctx ...interface{})  { root.Info(msg, ctx...) }
func Warn(msg string, ctx ...interface{})  { root.Warn(msg, ctx...) }
func Error(msg string, ctx ...interface{}) { root.Error(msg, ctx...) }

func write(lvl int, tag, msg string, base, ctx []interface{}) {
	if lvl < level {
		return
	}
	var b strings.Builder
	b.WriteString(tag)
	b.WriteString(" ")
	b.WriteString(msg)
	for _, kv := range [][]interface{}{base, ctx} {
		for i := 0; i+1 < len(kv); i += 2 {
			fmt.Fprintf(&b, " %v=%v", kv[i], kv[i+1])
		}
	}
	b.WriteString("\n")
	mu.Lock()
	os.Stderr.WriteString(b.String())
	mu.Unlock()
}
