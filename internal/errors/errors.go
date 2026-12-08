// Package errors is a minimal stand-in for github.com/cockroachdb/errors that
// keeps this trimmed module free of third-party dependencies.
package errors

import (
	stderrors "errors"
	"fmt"
)

// New returns a new error with the given message.
func New(msg string) error { return stderrors.New(msg) }

// Newf formats a new error.
func Newf(format string, args ...interface{}) error { return fmt.Errorf(format, args...) }

// Errorf formats a new error.
func Errorf(format string, args ...interface{}) error { return fmt.Errorf(format, args...) }

// AssertionFailedf formats an assertion failure.
func AssertionFailedf(format string, args ...interface{}) error {
	return fmt.Errorf("assertion failed: "+format, args...)
}

// Is reports whether any error in err's chain matches target.
func Is(err, target error) bool { return stderrors.Is(err, target) }

// Safe marks a value as safe for reporting; it is the identity here.
func Safe(v interface{}) interface{} { return v }

type withDetail struct {
	cause  error
	detail string
}

func (w *withDetail) Error() string { return w.cause.Error() + w.detail }
func (w *withDetail) Unwrap() error { return w.cause }

// WithSafeDetails annotates err with formatted details.
func WithSafeDetails(err error, format string, args ...interface{}) error {
	return &withDetail{cause: err, detail: fmt.Sprintf(format, args...)}
}
