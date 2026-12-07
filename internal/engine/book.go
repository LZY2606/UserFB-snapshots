package engine

// Workbook storage, the single calculation pass, and mutation primitives.

import (
	"fmt"
	"math"
	"sort"
	"strconv"
	"strings"
)

type cellKind uint8

const (
	kindEmpty  cellKind = iota
	kindManual          // persisted: hand-written integer literal
	kindScalar          // persisted: scalar formula
	kindSource          // persisted: array formula anchor
	kindResult          // derived: published array result cell
)

type cell struct {
	kind  cellKind
	text  string // manual literal text, or formula text without '='
	expr  Expr   // derived: parsed scalar expression
	val   int64  // derived: published number
	error string // derived: published error code
}

// Meta is the persisted definition of an array source.
type Meta struct {
	Spec SeqSpec
	Raw  string // formula text exactly as typed, including the leading '='
	Text string // formula text without the leading '='
}

// Array is the claim of a source produced by the latest calculation pass.
type Array struct {
	Anchor  Coord   `json:"anchor"`
	Spec    SeqSpec `json:"spec"`
	Live    bool    `json:"live"`
	R1      int     `json:"r1"`
	C1      int     `json:"c1"`
	R2      int     `json:"r2"`
	C2      int     `json:"c2"`
	Blocker string  `json:"blocker,omitempty"`
	Reason  string  `json:"reason,omitempty"`
}

func (a *Array) contains(c Coord) bool {
	return a.Live && c.Row >= a.R1 && c.Row <= a.R2 && c.Col >= a.C1 && c.Col <= a.C2
}

// Book is a workbook plus calculation engine. It is not safe for concurrent
// use; the session and HTTP layers serialize access.
type Book struct {
	cells  [][]cell
	metas  map[Coord]*Meta
	arrays map[Coord]*Array
}

func NewBook() *Book {
	b := &Book{
		cells:  make([][]cell, GridRows),
		metas:  make(map[Coord]*Meta),
		arrays: make(map[Coord]*Array),
	}
	for r := range b.cells {
		b.cells[r] = make([]cell, GridCols)
	}
	return b
}

func (b *Book) at(c Coord) *cell { return &b.cells[c.Row-1][c.Col-1] }

// IsSource reports whether c is an array source anchor (blocked or live).
func (b *Book) IsSource(c Coord) bool { _, ok := b.metas[c]; return ok }

// IsResult reports whether c is an occupied result cell of source.
func (b *Book) IsResult(c Coord, source Coord) bool {
	a, ok := b.arrays[source]
	return ok && a.contains(c) && c != source
}

// SourceOf returns the live source that publishes c as a result cell.
func (b *Book) SourceOf(c Coord) (Coord, bool) {
	for anchor, a := range b.arrays {
		if a.contains(c) && c != anchor {
			return anchor, true
		}
	}
	return Coord{}, false
}

// OwnedResultAt reports whether c is a published result cell of any live
// array (anchors excluded: they are sources, not results).
func (b *Book) OwnedResultAt(c Coord) (Coord, bool) { return b.SourceOf(c) }

// ArrayAt returns the latest claim for an array source.
func (b *Book) ArrayAt(anchor Coord) (Array, bool) {
	a, ok := b.arrays[anchor]
	if !ok {
		return Array{}, false
	}
	return *a, true
}

// Meta returns the source definition at c.
func (b *Book) Meta(c Coord) (Meta, bool) {
	m, ok := b.metas[c]
	if !ok {
		return Meta{}, false
	}
	return *m, true
}

// Arrays returns all claims (live and blocked).
func (b *Book) Arrays() []Array {
	out := make([]Array, 0, len(b.arrays))
	for _, a := range b.arrays {
		out = append(out, *a)
	}
	return out
}

// Display is the JSON view of a cell for the browser.
type Display struct {
	Text    string `json:"text"`
	Kind    string `json:"kind"` // empty number text formula source blocked error
	Blocker string `json:"blocker,omitempty"`
	Source  string `json:"source,omitempty"`
	Reason  string `json:"reason,omitempty"`
	Raw     string `json:"raw,omitempty"`
}

func (b *Book) Display(c Coord) Display {
	if !c.Valid() {
		return Display{Text: "#REF", Kind: "error"}
	}
	if a, ok := b.arrays[c]; ok {
		if !a.Live {
			return Display{
				Text:    "阻挡" + a.Blocker,
				Kind:    "blocked",
				Blocker: a.Blocker,
				Source:  c.String(),
				Reason:  a.Reason,
				Raw:     b.metas[c].Raw,
			}
		}
		return Display{
			Text:   strconv.FormatInt(b.at(c).val, 10),
			Kind:   "source",
			Source: c.String(),
			Raw:    b.metas[c].Raw,
		}
	}
	k := b.at(c)
	switch k.kind {
	case kindManual:
		return Display{Text: k.text, Kind: "text"}
	case kindScalar:
		if k.error != "" {
			return Display{Text: k.error, Kind: "error", Raw: "=" + k.text}
		}
		return Display{Text: strconv.FormatInt(k.val, 10), Kind: "formula", Raw: "=" + k.text}
	case kindResult:
		if src, ok := b.SourceOf(c); ok {
			return Display{Text: strconv.FormatInt(k.val, 10), Kind: "result", Source: src.String()}
		}
		return Display{Text: strconv.FormatInt(k.val, 10), Kind: "number"}
	}
	return Display{Text: "", Kind: "empty"}
}

// DisplayText is the visible text only.
func (b *Book) DisplayText(c Coord) string { return b.Display(c).Text }

// Value is a calculated value: a number or an error code.
type Value struct {
	Number int64
	Err    string
}

func (v Value) String() string {
	if v.Err != "" {
		return v.Err
	}
	return strconv.FormatInt(v.Number, 10)
}

// ValueOf is how formulas read a cell. Manual/scalar/source/result cells
// contribute their number; scalar or array errors stay errors; empty and
// released cells are 0.
func (b *Book) ValueOf(c Coord) Value {
	if !c.Valid() {
		return Value{Err: "#REF"}
	}
	k := b.at(c)
	if k.kind == kindManual || k.kind == kindScalar || k.kind == kindSource || k.kind == kindResult {
		if k.error != "" {
			return Value{Err: k.error}
		}
		return Value{Number: k.val}
	}
	return Value{Number: 0}
}

// Recalculate derives all published state from the persisted layout. Every
// mutation runs this, so edits, deletes, moves and undo all converge on the
// same rules and stale array ownership can never linger.
func (b *Book) Recalculate() error {
	// Phase 0: reset derived state. Published array result cells revert to
	// empty; persisted cells keep their kind and text.
	for r := 1; r <= GridRows; r++ {
		for c := 1; c <= GridCols; c++ {
			k := b.at(Coord{Row: r, Col: c})
			if k.kind == kindResult {
				*k = cell{}
				continue
			}
			k.error = ""
			k.expr = nil
			switch k.kind {
			case kindManual:
				if n, err := parseLiteral(k.text); err == nil {
					k.val = n
				} else {
					k.error = "#ERROR"
				}
			default:
				k.val = 0
			}
			if k.kind == kindScalar {
				parsed, err := ParseFormula(k.text)
				if err != nil || parsed.Scalar == nil {
					k.error = "#ERROR"
					continue
				}
				k.expr = parsed.Scalar
			}
		}
	}
	// A source anchor whose metadata disappeared is no longer a source.
	for coord, k := range b.allCells() {
		if k.kind == kindSource {
			if _, ok := b.metas[coord]; !ok {
				*k = cell{}
			}
		}
	}

	b.arrays = make(map[Coord]*Array, len(b.metas))

	// Claim pass: row-major so first-come-first-served is deterministic.
	for r := 1; r <= GridRows; r++ {
		for c := 1; c <= GridCols; c++ {
			anchor := Coord{Row: r, Col: c}
			meta, ok := b.metas[anchor]
			if !ok {
				continue
			}
			a := &Array{Anchor: anchor, Spec: meta.Spec, Live: true}
			a.R1, a.C1 = anchor.Row, anchor.Col
			a.R2 = anchor.Row + meta.Spec.Rows - 1
			a.C2 = anchor.Col + meta.Spec.Cols - 1
			if a.R2 > GridRows || a.C2 > GridCols {
				a.Live = false
				a.Blocker = anchor.String()
				a.Reason = "数组超出表格边界"
				b.arrays[anchor] = a
				continue
			}
			if blocker, reason, ok := b.claim(a); !ok {
				a.Live = false
				a.Blocker = blocker.String()
				a.Reason = reason
			}
			b.arrays[anchor] = a
		}
	}

	// Publish array values. Row-major by row, then column, so SEQ increments
	// left-to-right and wraps to the next row.
	for r := 1; r <= GridRows; r++ {
		for c := 1; c <= GridCols; c++ {
			anchor := Coord{Row: r, Col: c}
			if a, ok := b.arrays[anchor]; ok && a.Live {
				b.fillArray(a)
			}
		}
	}

	// Scalar pass, depth-first with a stack set for cycle detection.
	for r := 1; r <= GridRows; r++ {
		for c := 1; c <= GridCols; c++ {
			coord := Coord{Row: r, Col: c}
			if b.at(coord).kind != kindScalar {
				continue
			}
			v := b.evalScalar(coord, map[Coord]bool{})
			k := b.at(coord)
			if v.Err != "" {
				k.error = v.Err
				k.val = 0
			} else {
				k.val = v.Number
				k.error = ""
			}
		}
	}
	return nil
}

func (b *Book) allCells() map[Coord]*cell {
	out := make(map[Coord]*cell, GridRows*GridCols)
	for r := 1; r <= GridRows; r++ {
		for c := 1; c <= GridCols; c++ {
			out[Coord{Row: r, Col: c}] = b.at(Coord{Row: r, Col: c})
		}
	}
	return out
}

// claim checks one source's rectangle against everything already placed:
// other sources (live or blocked), hand-written values, scalar formulas and
// other live arrays' result cells. The anchor itself belongs to this source.
func (b *Book) claim(a *Array) (Coord, string, bool) {
	for row := a.R1; row <= a.R2; row++ {
		for col := a.C1; col <= a.C2; col++ {
			c := Coord{Row: row, Col: col}
			if c == a.Anchor {
				continue
			}
			if _, ok := b.metas[c]; ok {
				return c, "另一数组的源格", false
			}
			switch b.at(c).kind {
			case kindManual, kindScalar:
				return c, "手写值", false
			}
			for other, oa := range b.arrays {
				if other == a.Anchor || !oa.Live {
					continue
				}
				if oa.contains(c) {
					if _, isSrc := b.metas[c]; isSrc {
						return c, "另一数组的源格", false
					}
					return c, "另一数组的结果格", false
				}
			}
		}
	}
	return Coord{}, "", true
}

func (b *Book) fillArray(a *Array) {
	anchor := b.at(a.Anchor)
	anchor.kind = kindSource
	n := a.Spec.Start
	for row := a.R1; row <= a.R2; row++ {
		for col := a.C1; col <= a.C2; col++ {
			c := Coord{Row: row, Col: col}
			k := b.at(c)
			if c != a.Anchor {
				k.kind = kindResult
			}
			k.val = n
			k.error = ""
			if n < math.MaxInt64 {
				n++
			}
		}
	}
}

// evalScalar evaluates the scalar formula at c with DFS cycle detection.
func (b *Book) evalScalar(c Coord, seen map[Coord]bool) Value {
	k := b.at(c)
	if k.kind != kindScalar {
		return b.ValueOf(c)
	}
	if seen[c] {
		return Value{Err: "#CYCLE"}
	}
	if k.error != "" {
		return Value{Err: k.error}
	}
	if k.expr == nil {
		return Value{Err: "#ERROR"}
	}
	seen[c] = true
	v := b.evalExpr(k.expr, seen)
	delete(seen, c)
	return v
}

func (b *Book) evalExpr(e Expr, seen map[Coord]bool) Value {
	switch x := e.(type) {
	case Literal:
		return Value{Number: x.Value}
	case Neg:
		v := b.evalExpr(x.X, seen)
		if v.Err != "" {
			return v
		}
		return Value{Number: -v.Number}
	case Bin:
		l := b.evalExpr(x.L, seen)
		if l.Err != "" {
			return l
		}
		r := b.evalExpr(x.R, seen)
		if r.Err != "" {
			return r
		}
		switch x.Op {
		case '+':
			return Value{Number: l.Number + r.Number}
		case '-':
			return Value{Number: l.Number - r.Number}
		case '*':
			return Value{Number: l.Number * r.Number}
		}
		return Value{Err: "#ERROR"}
	case Ref:
		if b.IsSource(x.At) {
			// A blocked source contributes 0; it shows "阻挡…" as text.
			if a, ok := b.arrays[x.At]; ok && !a.Live {
				return Value{Number: 0}
			}
			return b.ValueOf(x.At)
		}
		if b.at(x.At).kind == kindScalar {
			return b.evalScalar(x.At, seen)
		}
		return b.ValueOf(x.At)
	}
	return Value{Err: "#ERROR"}
}

// Apply enters raw text at c: "=formula" or an integer literal; empty clears.
// Persisted layout only; callers handle history and result-cell rejection.
func (b *Book) Apply(c Coord, raw string) error {
	raw = strings.TrimSpace(raw)
	if !c.Valid() {
		return fmt.Errorf("单元格超出表格范围")
	}
	if raw == "" {
		delete(b.metas, c)
		*b.at(c) = cell{}
		return b.Recalculate()
	}
	if raw[0] == '=' {
		parsed, err := ParseFormula(raw[1:])
		if err != nil {
			return err
		}
		if parsed.Seq != nil {
			b.metas[c] = &Meta{Spec: *parsed.Seq, Raw: raw, Text: raw[1:]}
			*b.at(c) = cell{kind: kindSource}
			return b.Recalculate()
		}
		delete(b.metas, c)
		*b.at(c) = cell{kind: kindScalar, text: raw[1:]}
		return b.Recalculate()
	}
	n, err := parseLiteral(raw)
	if err != nil {
		return err
	}
	delete(b.metas, c)
	*b.at(c) = cell{kind: kindManual, text: raw, val: n}
	return b.Recalculate()
}

func parseLiteral(raw string) (int64, error) {
	s := strings.TrimSpace(raw)
	neg := false
	if s != "" && (s[0] == '-' || s[0] == '+') {
		neg = s[0] == '-'
		s = s[1:]
	}
	if s == "" {
		return 0, fmt.Errorf("值必须是整数常量")
	}
	for i := 0; i < len(s); i++ {
		if !isDigit(s[i]) {
			return 0, fmt.Errorf("值必须是整数常量")
		}
	}
	n, err := strconv.ParseInt(s, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("整数超出 64 位范围")
	}
	if neg {
		n = -n
	}
	return n, nil
}

// ClassifyInput decides how editor text would be treated without applying it.
func ClassifyInput(raw string) InputKind {
	raw = strings.TrimSpace(raw)
	if raw == "" {
		return InputEmpty
	}
	if raw[0] == '=' {
		return InputFormula
	}
	if _, err := parseLiteral(raw); err == nil {
		return InputLiteral
	}
	return InputInvalid
}

// InputKind classifies editor input.
type InputKind int

const (
	InputInvalid InputKind = iota
	InputEmpty
	InputFormula
	InputLiteral
)

// Text returns the persisted text of a cell as the editor would load it.
func (b *Book) Text(c Coord) string {
	if !c.Valid() {
		return ""
	}
	k := b.at(c)
	switch k.kind {
	case kindManual:
		return k.text
	case kindScalar:
		return "=" + k.text
	case kindSource:
		if m, ok := b.metas[c]; ok {
			return m.Raw
		}
	}
	return ""
}

// View is the complete JSON state sent to the browser.
type View struct {
	Rows     int                `json:"rows"`
	Cols     int                `json:"cols"`
	Cells    map[string]Display `json:"cells"`
	Arrays   []Array            `json:"arrays"`
	CanUndo  bool               `json:"canUndo"`
	CanRedo  bool               `json:"canRedo"`
	UndoHint string             `json:"undoHint,omitempty"`
	Message  string             `json:"message,omitempty"`
}

// BuildView serializes every non-empty cell and the array claims.
func (b *Book) BuildView() View {
	v := View{
		Rows:   GridRows,
		Cols:   GridCols,
		Cells:  make(map[string]Display, GridRows*GridCols),
		Arrays: make([]Array, 0, len(b.arrays)),
	}
	for r := 1; r <= GridRows; r++ {
		for c := 1; c <= GridCols; c++ {
			coord := Coord{Row: r, Col: c}
			d := b.Display(coord)
			if d.Kind != "empty" {
				v.Cells[coord.String()] = d
			}
		}
	}
	v.Arrays = v.Arrays[:0]
	for _, a := range b.arrays {
		v.Arrays = append(v.Arrays, *a)
	}
	sort.Slice(v.Arrays, func(i, j int) bool {
		if v.Arrays[i].Anchor.Row != v.Arrays[j].Anchor.Row {
			return v.Arrays[i].Anchor.Row < v.Arrays[j].Anchor.Row
		}
		return v.Arrays[i].Anchor.Col < v.Arrays[j].Anchor.Col
	})
	return v
}

// View is the session-level view: book cells plus undo availability.
func (s *Session) View() *View {
	v := s.book.BuildView()
	v.CanUndo = s.history.CanUndo()
	v.CanRedo = s.history.CanRedo()
	if v.CanUndo {
		v.UndoHint = s.historyLabel()
	}
	return &v
}

func (s *Session) historyLabel() string {
	if !s.history.CanUndo() {
		return ""
	}
	return s.history.entries[s.history.index-1].Label
}

// CheckPlacement validates an array of spec anchored at dst against the
// current workbook without changing it. Used by tests and by any caller that
// wants to preview a claim.
func (b *Book) CheckPlacement(dst Coord, spec SeqSpec) (Coord, string, bool) {
	a := &Array{Anchor: dst, Spec: spec, Live: true}
	a.R1, a.C1 = dst.Row, dst.Col
	a.R2 = dst.Row + spec.Rows - 1
	a.C2 = dst.Col + spec.Cols - 1
	if a.R2 > GridRows || a.C2 > GridCols {
		return dst, "数组超出表格边界", false
	}
	return b.claim(a)
}

// PlacementFree reports whether a source can be placed at dst while the
// source currently at from is ignored. It is used before a move: cells that
// the source itself releases count as free, but anything else (text, another
// source, another live array) blocks the whole move.
func (b *Book) PlacementFree(from, dst Coord, spec SeqSpec) (Coord, string, bool) {
	trial := b.withoutSource(from)
	a := &Array{Anchor: dst, Spec: spec, Live: true}
	a.R1, a.C1 = dst.Row, dst.Col
	a.R2 = dst.Row + spec.Rows - 1
	a.C2 = dst.Col + spec.Cols - 1
	if a.R2 > GridRows || a.C2 > GridCols {
		return dst, "数组超出表格边界", false
	}
	// The destination cell itself would be overwritten by the source formula
	// when an array is entered there. For a move that is destructive, so any
	// existing content at dst blocks — even though the claim pass lets a
	// fresh array replace its own anchor in normal editing.
	switch trial.at(dst).kind {
	case kindManual, kindScalar:
		return dst, "手写值", false
	}
	if _, ok := trial.metas[dst]; ok {
		return dst, "另一数组的源格", false
	}
	for _, oa := range trial.arrays {
		if oa.Live && oa.contains(dst) {
			// Placing onto a result of the moving array itself is fine.
			if oa.Anchor == from {
				continue
			}
			return dst, "另一数组的结果格", false
		}
	}
	return trial.claim(a)
}

// withoutSource returns a shallow copy of the claim book with the source at
// from removed (metadata, cell state and claim) and everything recalculated.
// The receiver is untouched.
func (b *Book) withoutSource(from Coord) *Book {
	clone := &Book{
		cells:  make([][]cell, GridRows),
		metas:  make(map[Coord]*Meta, len(b.metas)),
		arrays: make(map[Coord]*Array, len(b.arrays)),
	}
	for r := 0; r < GridRows; r++ {
		clone.cells[r] = make([]cell, GridCols)
		copy(clone.cells[r], b.cells[r])
	}
	for k, v := range b.metas {
		cp := *v
		clone.metas[k] = &cp
	}
	for k, v := range b.arrays {
		cp := *v
		clone.arrays[k] = &cp
	}
	delete(clone.metas, from)
	if clone.cells[from.Row-1][from.Col-1].kind == kindSource {
		clone.cells[from.Row-1][from.Col-1] = cell{}
	}
	_ = clone.Recalculate()
	return clone
}

// isSourceAnchor reports metadata presence (blocked or live).
func (b *Book) isSourceAnchor(c Coord) bool { return b.IsSource(c) }

// moveState relocates a persisted cell state without recalculating.
func (b *Book) moveState(from, dst Coord) {
	state := *b.at(from)
	*b.at(from) = cell{}
	*b.at(dst) = state
}

// VerifyOwnership is the anti-ghost invariant check run after every action:
// every published result cell must lie in exactly one live rectangle and
// must not be a persisted cell; every source must have a claim.
func (b *Book) VerifyOwnership() error {
	for _, a := range b.arrays {
		if !a.Live {
			continue
		}
		for row := a.R1; row <= a.R2; row++ {
			for col := a.C1; col <= a.C2; col++ {
				c := Coord{Row: row, Col: col}
				if c == a.Anchor {
					if !b.IsSource(c) {
						return fmt.Errorf("内部错误：%s 的源格定义丢失", a.Anchor)
					}
					continue
				}
				if _, ok := b.metas[c]; ok {
					return fmt.Errorf("内部错误：%s 同时是 %s 的结果格和数组源格", c, a.Anchor)
				}
				if b.at(c).kind != kindResult {
					return fmt.Errorf("内部错误：%s 应是 %s 的结果格", c, a.Anchor)
				}
			}
		}
	}
	for c := range b.metas {
		if _, ok := b.arrays[c]; !ok {
			return fmt.Errorf("内部错误：源格 %s 没有计算结果", c)
		}
	}
	for r := 1; r <= GridRows; r++ {
		for col := 1; col <= GridCols; col++ {
			c := Coord{Row: r, Col: col}
			if b.at(c).kind == kindResult {
				found := false
				for _, a := range b.arrays {
					if a.contains(c) && c != a.Anchor {
						found = true
						break
					}
				}
				if !found {
					return fmt.Errorf("内部错误：%s 残留结果格占用", c)
				}
			}
		}
	}
	return nil
}
