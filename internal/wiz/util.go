package wiz

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"time"
)

// randHex returns n random bytes encoded as lowercase hex (2n chars).
func randHex(n int) string {
	b := make([]byte, n)
	if _, err := rand.Read(b); err != nil {
		// crypto/rand failure is catastrophic and practically impossible.
		return fmt.Sprintf("%d", time.Now().UnixNano())
	}
	return hex.EncodeToString(b)
}

// newRunID builds a sortable, unique run identifier.
func newRunID() string {
	return fmt.Sprintf("run-%s-%s", time.Now().Format("20060102T150405.000"), randHex(3))
}

// modeString renders permission bits as an octal string for the UI.
func modeString(m uint32) string {
	return fmt.Sprintf("%04o", m&0o7777)
}
