package interp

import "fmt"

// Position 指向源码中的一个位置，行列均从 1 开始。
type Position struct {
	Line   int `json:"line"`
	Column int `json:"col"`
	Offset int `json:"-"`
}

func (p Position) String() string {
	return fmt.Sprintf("%d:%d", p.Line, p.Column)
}

// SourceError 携带源码位置的编译期错误（词法/语法错误）。
type SourceError struct {
	Pos Position
	Msg string
}

func (e *SourceError) Error() string {
	return fmt.Sprintf("语法错误 %s: %s", e.Pos, e.Msg)
}

func errorAt(pos Position, format string, args ...any) error {
	return &SourceError{Pos: pos, Msg: fmt.Sprintf(format, args...)}
}
