// Package zap is a minimal structured logger with the subset of the
// go.uber.org/zap API used by this module. Output goes to stderr only when
// WAL_LOG=1 is set.
package zap

import (
	"fmt"
	"os"
	"strings"
	"time"
)

type Field struct {
	Key string
	Val any
}

func String(k, v string) Field                 { return Field{k, v} }
func Strings(k string, v []string) Field       { return Field{k, v} }
func Int(k string, v int) Field                { return Field{k, v} }
func Int64(k string, v int64) Field            { return Field{k, v} }
func Uint64(k string, v uint64) Field          { return Field{k, v} }
func Duration(k string, v time.Duration) Field { return Field{k, v} }
func Error(err error) Field                    { return Field{"error", err} }

type Logger struct{ enabled bool }

func NewNop() *Logger     { return &Logger{} }
func NewExample() *Logger { return &Logger{enabled: true} }

// NewFromEnv returns a logger that prints when WAL_LOG=1.
func NewFromEnv() *Logger { return &Logger{enabled: os.Getenv("WAL_LOG") == "1"} }

func (l *Logger) log(level, msg string, fs []Field) string {
	var sb strings.Builder
	sb.WriteString(level)
	sb.WriteString("\t")
	sb.WriteString(msg)
	for _, f := range fs {
		fmt.Fprintf(&sb, "\t%s=%v", f.Key, f.Val)
	}
	s := sb.String()
	if l != nil && l.enabled {
		fmt.Fprintln(os.Stderr, s)
	}
	return s
}

func (l *Logger) Debug(msg string, fs ...Field) { l.log("DEBUG", msg, fs) }
func (l *Logger) Info(msg string, fs ...Field)  { l.log("INFO", msg, fs) }
func (l *Logger) Warn(msg string, fs ...Field)  { l.log("WARN", msg, fs) }
func (l *Logger) Error(msg string, fs ...Field) { l.log("ERROR", msg, fs) }
func (l *Logger) Panic(msg string, fs ...Field) { panic(l.log("PANIC", msg, fs)) }
func (l *Logger) Fatal(msg string, fs ...Field) {
	fmt.Fprintln(os.Stderr, l.log("FATAL", msg, fs))
	os.Exit(1)
}
