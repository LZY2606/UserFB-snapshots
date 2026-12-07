package engine

// Cell coordinates, addressing and grid constants.

import (
	"fmt"
	"strconv"
	"strings"
)

const (
	GridRows = 40
	GridCols = 32
)

// Coord is a one-based cell coordinate. A1 is {Row:1, Col:1}.
type Coord struct {
	Row int `json:"r"`
	Col int `json:"c"`
}

func (c Coord) Valid() bool {
	return c.Row >= 1 && c.Row <= GridRows && c.Col >= 1 && c.Col <= GridCols
}

func (c Coord) String() string { return ColumnName(c.Col) + strconv.Itoa(c.Row) }

// ColumnName converts a one-based column number into letters.
func ColumnName(col int) string {
	name := ""
	for col > 0 {
		col--
		name = string(rune('A'+col%26)) + name
		col /= 26
	}
	return name
}

// ParseCoord parses an absolute A1-style address, case-insensitively.
func ParseCoord(s string) (Coord, error) {
	s = strings.TrimSpace(s)
	if s == "" {
		return Coord{}, fmt.Errorf("地址为空")
	}
	i := 0
	for i < len(s) && isLetter(s[i]) {
		i++
	}
	if i == 0 || i == len(s) {
		return Coord{}, fmt.Errorf("地址须由列字母和行号组成：%q", s)
	}
	col := 0
	for j := 0; j < i; j++ {
		col = col*26 + int(upper(s[j])-'A'+1)
		if col > GridCols {
			return Coord{}, fmt.Errorf("列超出表格范围：%s", s)
		}
	}
	digits := s[i:]
	if len(digits) > 1 && digits[0] == '0' {
		return Coord{}, fmt.Errorf("行号不能以零开头：%q", s)
	}
	row, err := strconv.Atoi(digits)
	if err != nil || row < 1 || row > GridRows {
		return Coord{}, fmt.Errorf("行号超出表格范围：%s", s)
	}
	return Coord{Row: row, Col: col}, nil
}

func isLetter(b byte) bool { return (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') }
func isDigit(b byte) bool  { return b >= '0' && b <= '9' }

func upper(b byte) byte {
	if b >= 'a' && b <= 'z' {
		return b - 'a' + 'A'
	}
	return b
}
