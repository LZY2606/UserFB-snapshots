package sheet

import (
	"fmt"
	"strconv"
	"strings"
)

// Coord is a 1-based worksheet coordinate.
type Coord struct {
	Row int
	Col int
}

const (
	MaxRows = 100000
	MaxCols = 16384
)

// ParseCoord parses an A1-style address. References are absolute and are never
// rewritten when a source cell moves.
func ParseCoord(s string) (Coord, error) {
	s = strings.TrimSpace(s)
	if s == "" {
		return Coord{}, fmt.Errorf("empty address")
	}
	s = strings.ToUpper(s)
	i := 0
	col := 0
	for i < len(s) && s[i] >= 'A' && s[i] <= 'Z' {
		col = col*26 + int(s[i]-'A'+1)
		if col > MaxCols {
			return Coord{}, fmt.Errorf("column out of range in %q", s)
		}
		i++
	}
	if i == 0 || i == len(s) {
		return Coord{}, fmt.Errorf("invalid address %q", s)
	}
	if s[i] < '0' || s[i] > '9' {
		return Coord{}, fmt.Errorf("invalid address %q", s)
	}
	row, err := strconv.Atoi(s[i:])
	if err != nil || row < 1 || row > MaxRows {
		return Coord{}, fmt.Errorf("row out of range in %q", s)
	}
	return Coord{Row: row, Col: col}, nil
}

// Address returns the canonical A1-style address.
func (c Coord) Address() string {
	return ColumnName(c.Col) + strconv.Itoa(c.Row)
}

// ColumnName returns the A1 column label (1 -> A, 27 -> AA).
func ColumnName(col int) string {
	if col < 1 {
		return "?"
	}
	var out []byte
	for col > 0 {
		col--
		out = append([]byte{byte('A' + col%26)}, out...)
		col /= 26
	}
	return string(out)
}

func compareCoord(a, b Coord) int {
	if a.Row != b.Row {
		if a.Row < b.Row {
			return -1
		}
		return 1
	}
	if a.Col != b.Col {
		if a.Col < b.Col {
			return -1
		}
		return 1
	}
	return 0
}

func (c Coord) inRect(anchor Coord, rows, cols int) bool {
	return c.Row >= anchor.Row && c.Row < anchor.Row+rows &&
		c.Col >= anchor.Col && c.Col < anchor.Col+cols
}

func rectsIntersect(a Coord, ar, ac int, b Coord, br, bc int) bool {
	return a.Row < b.Row+br && b.Row < a.Row+ar &&
		a.Col < b.Col+bc && b.Col < a.Col+ac
}
