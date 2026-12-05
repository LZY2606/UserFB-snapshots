// Package patch implements the simplified line-patch review workflow:
// byte-faithful line splitting, LCS base->work mapping, ambiguity
// detection, batch overlap rejection, atomic writes and undo backups.
//
// The format handled here is the material's simplified line patch:
// a hunk carries a 1-based inclusive baseline line interval, the old
// line contents and the new line contents. No git-patch extensions are
// supported.
package patch

import (
	"crypto/sha256"
	"encoding/hex"
)

// Line is one physical line of a file. Text excludes the line-ending
// bytes; EOL is the terminator actually found ("\n", "\r\n", or "" for
// a final line without a terminator).
type Line struct {
	Text string `json:"text"`
	EOL  string `json:"eol"`
}

// Raw returns the exact original bytes of the line (content + terminator).
func (l Line) Raw() string { return l.Text + l.EOL }

// SplitLines splits file bytes into physical lines while keeping every
// terminator attached to its line. Concatenating Raw() over the result
// reproduces the input byte for byte. An empty file yields no lines.
func SplitLines(data []byte) []Line {
	if len(data) == 0 {
		return nil
	}
	lines := make([]Line, 0, bytesCountNewline(data))
	start := 0
	for i := 0; i < len(data); i++ {
		if data[i] != '\n' {
			continue
		}
		seg := data[start : i+1]
		line := Line{EOL: "\n"}
		if len(seg) >= 2 && seg[len(seg)-2] == '\r' {
			line.Text = string(seg[:len(seg)-2])
			line.EOL = "\r\n"
		} else {
			line.Text = string(seg[:len(seg)-1])
		}
		lines = append(lines, line)
		start = i + 1
	}
	if start < len(data) {
		// Final segment without a trailing newline.
		lines = append(lines, Line{Text: string(data[start:]), EOL: ""})
	}
	return lines
}

func bytesCountNewline(data []byte) int {
	n := 0
	for _, b := range data {
		if b == '\n' {
			n++
		}
	}
	if len(data) > 0 && data[len(data)-1] != '\n' {
		n++
	}
	return n
}

// JoinLines serializes lines back to bytes using each line's own EOL.
func JoinLines(lines []Line) []byte {
	total := 0
	for _, l := range lines {
		total += len(l.Text) + len(l.EOL)
	}
	out := make([]byte, 0, total)
	for _, l := range lines {
		out = append(out, l.Text...)
		out = append(out, l.EOL...)
	}
	return out
}

// SHA256Hex returns the hex SHA-256 digest of data.
func SHA256Hex(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

// EOLLabel describes a line terminator for the UI.
func EOLLabel(eol string) string {
	switch eol {
	case "\r\n":
		return "CRLF"
	case "\n":
		return "LF"
	case "":
		return "无换行"
	default:
		return "?"
	}
}
