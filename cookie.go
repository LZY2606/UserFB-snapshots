// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"fmt"
	"net/http"
	"strings"
)

// newCookieFromOptions returns an http.Cookie with the options set.
func newCookieFromOptions(name, value string, options *Options) *http.Cookie {
	return &http.Cookie{
		Name:        name,
		Value:       value,
		Path:        options.Path,
		Domain:      options.Domain,
		MaxAge:      options.MaxAge,
		Secure:      options.Secure,
		HttpOnly:    options.HttpOnly,
		Partitioned: options.Partitioned,
		SameSite:    options.SameSite,
	}

}

// validateCookie checks that the cookie name, value and options only contain
// bytes that are valid in a Set-Cookie header, so an atomic save can reject
// invalid cookies before anything is written to the response.
func validateCookie(c *http.Cookie) error {
	if !isCookieNameValid(c.Name) {
		return fmt.Errorf("sessions: invalid character in cookie name: %s",
			c.Name)
	}
	if !isCookieValueValid(c.Value) {
		return fmt.Errorf("sessions: invalid character in cookie value for %q",
			c.Name)
	}
	if !isCookiePathValid(c.Path) {
		return fmt.Errorf("sessions: invalid character in cookie path for %q",
			c.Name)
	}
	if strings.ContainsAny(c.Domain, " ;,\"\r\n") {
		return fmt.Errorf("sessions: invalid character in cookie domain for %q",
			c.Name)
	}
	return nil
}

// isCookieValueValid mirrors the byte rules of net/http for cookie values.
func isCookieValueValid(value string) bool {
	for i := 0; i < len(value); i++ {
		b := value[i]
		if b < 0x20 || b >= 0x7f || b == '"' || b == ';' || b == '\\' {
			return false
		}
	}
	return true
}

// isCookiePathValid mirrors the byte rules of net/http for cookie paths.
func isCookiePathValid(path string) bool {
	for i := 0; i < len(path); i++ {
		b := path[i]
		if b < 0x20 || b >= 0x7f || b == ';' {
			return false
		}
	}
	return true
}
