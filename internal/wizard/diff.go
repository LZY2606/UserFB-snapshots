package wizard

import (
	"bytes"
	"regexp"
	"strings"
	"unicode/utf8"
)

// DiffRow is one aligned row of a two-sided file comparison.
type DiffRow struct {
	Type string `json:"type"` // "equal" | "add" | "del"
	A    string `json:"a,omitempty"`
	B    string `json:"b,omitempty"`
	ANo  int    `json:"aNo,omitempty"` // 1-based line number on side A
	BNo  int    `json:"bNo,omitempty"` // 1-based line number on side B
}

// CompareView is the file comparison returned by the API and stdio protocol.
type CompareView struct {
	Rel    string      `json:"rel"`
	Mode   string      `json:"mode"`
	A      CompareSide `json:"a"`
	B      CompareSide `json:"b"`
	Equal  bool        `json:"equal"`
	Binary bool        `json:"binary"`
	Rows   []DiffRow   `json:"rows"`
}

// CompareSide describes one side of a comparison.
type CompareSide struct {
	Label  string `json:"label"`
	Exists bool   `json:"exists"`
	Size   int64  `json:"size"`
	SHA256 string `json:"sha256,omitempty"`
	Mode   uint32 `json:"mode,omitempty"`
	Text   string `json:"text,omitempty"`
}

var placeholderRe = regexp.MustCompile(`\{\{\s*([A-Za-z0-9_.-]+)\s*\}\}`)

// RenderTemplate replaces {{KEY}} placeholders with values. Unknown keys are
// left untouched so the comparison view can show them.
func RenderTemplate(src []byte, values map[string]string) []byte {
	return placeholderRe.ReplaceAllFunc(src, func(match []byte) []byte {
		name := placeholderRe.FindSubmatch(match)[1]
		if v, ok := values[string(name)]; ok {
			return []byte(v)
		}
		return match
	})
}

// IsText reports whether b looks like UTF-8 text (no NUL bytes).
func IsText(b []byte) bool {
	if len(b) == 0 {
		return true
	}
	if bytes.IndexByte(b, 0) >= 0 {
		return false
	}
	return utf8.Valid(b)
}

// LineDiff computes an aligned line diff using the LCS table. For very large
// inputs it falls back to a simple whole-side comparison to stay bounded.
func LineDiff(a, b []byte) []DiffRow {
	al := splitLines(string(a))
	bl := splitLines(string(b))
	return diffStrings(al, bl)
}

func splitLines(s string) []string {
	if s == "" {
		return nil
	}
	s = strings.TrimSuffix(s, "\n")
	if s == "" {
		return []string{""}
	}
	return strings.Split(s, "\n")
}

func diffStrings(a, b []string) []DiffRow {
	n, m := len(a), len(b)
	// Cap the LCS table: O(n*m) memory is not acceptable for huge files.
	if n*m > 4_000_000 {
		rows := make([]DiffRow, 0, n+m)
		for i, line := range a {
			rows = append(rows, DiffRow{Type: "del", A: line, ANo: i + 1})
		}
		for i, line := range b {
			rows = append(rows, DiffRow{Type: "add", B: line, BNo: i + 1})
		}
		return rows
	}

	lcs := make([][]int, n+1)
	for i := range lcs {
		lcs[i] = make([]int, m+1)
	}
	for i := n - 1; i >= 0; i-- {
		for j := m - 1; j >= 0; j-- {
			if a[i] == b[j] {
				lcs[i][j] = lcs[i+1][j+1] + 1
			} else if lcs[i+1][j] >= lcs[i][j+1] {
				lcs[i][j] = lcs[i+1][j]
			} else {
				lcs[i][j] = lcs[i][j+1]
			}
		}
	}

	rows := make([]DiffRow, 0, n+m)
	i, j := 0, 0
	aNo, bNo := 1, 1
	for i < n && j < m {
		if a[i] == b[j] {
			rows = append(rows, DiffRow{Type: "equal", A: a[i], B: b[j], ANo: aNo, BNo: bNo})
			i++
			j++
			aNo++
			bNo++
		} else if lcs[i+1][j] >= lcs[i][j+1] {
			rows = append(rows, DiffRow{Type: "del", A: a[i], ANo: aNo})
			i++
			aNo++
		} else {
			rows = append(rows, DiffRow{Type: "add", B: b[j], BNo: bNo})
			j++
			bNo++
		}
	}
	for ; i < n; i++ {
		rows = append(rows, DiffRow{Type: "del", A: a[i], ANo: aNo})
		aNo++
	}
	for ; j < m; j++ {
		rows = append(rows, DiffRow{Type: "add", B: b[j], BNo: bNo})
		bNo++
	}
	return rows
}
