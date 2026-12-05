package sheet

import (
	"encoding/json"
	"fmt"
	"math"
	"sort"
	"strconv"
	"strings"
	"sync"
)

// Engine owns the workbook and all calculation state. Every exported method is
// serialized by a mutex; Go is the single source of truth for formulas and
// derived values.
type Engine struct {
	mu      sync.Mutex
	rows    int
	cols    int
	cells   map[Coord]*cell
	arrays  map[Coord]*arrayRec
	owners  map[Coord]Coord
	numbers map[Coord]int64
	scalars map[Coord]scalarResult
	views   map[Coord]CellView
	history []snapshot
	redo    []snapshot
	version int
	nextRev int64
}

type inputKind int

const (
	inputValue inputKind = iota
	inputFormula
)

type cell struct {
	input   string
	kind    inputKind
	value   int64
	formula parsedFormula
	rev     int64
}

type sortedAddr []Coord

func (s sortedAddr) Less(i, j int) bool { return compareCoord(s[i], s[j]) < 0 }
func (s sortedAddr) Swap(i, j int)      { s[i], s[j] = s[j], s[i] }
func (s sortedAddr) Len() int           { return len(s) }

type snapshot struct {
	cells map[Coord]cell // cell values, including parsed formulas
}

type arrayRec struct {
	rows      int
	cols      int
	start     int64
	blocked   bool
	blockers  []string
	published bool
}

type scalarStatus int

const (
	scalarOK scalarStatus = iota
	scalarCycle
	scalarError
)

type scalarResult struct {
	status scalarStatus
	num    int64
	msg    string
}

// CellView is the wire representation of one displayed cell.
type CellView struct {
	Address  string   `json:"address"`
	Kind     string   `json:"kind"`
	Text     string   `json:"text"`
	Value    *int64   `json:"value,omitempty"`
	Input    string   `json:"input,omitempty"`
	Formula  string   `json:"formula,omitempty"`
	Source   string   `json:"source,omitempty"`
	Rows     int      `json:"rows,omitempty"`
	Cols     int      `json:"cols,omitempty"`
	Blockers []string `json:"blockers,omitempty"`
	Error    string   `json:"error,omitempty"`
}

// ArrayView describes one SEQ source rectangle.
type ArrayView struct {
	Source   string   `json:"source"`
	Rows     int      `json:"rows"`
	Cols     int      `json:"cols"`
	State    string   `json:"state"`
	Blockers []string `json:"blockers,omitempty"`
}

// State is the complete rendered workbook plus small amounts of UI metadata.
type State struct {
	Rows    int                 `json:"rows"`
	Cols    int                 `json:"cols"`
	Cells   map[string]CellView `json:"cells"`
	Arrays  []ArrayView         `json:"arrays"`
	Version int                 `json:"version"`
	Undo    int                 `json:"undo"`
	Redo    int                 `json:"redo"`
}

// ActionOutcome reports the result of a mutation or a rejected UI command.
type ActionOutcome struct {
	OK      bool      `json:"ok"`
	Code    string    `json:"code,omitempty"`
	Message string    `json:"message,omitempty"`
	Source  string    `json:"source,omitempty"`
	Changed []string  `json:"changed,omitempty"`
	Version int       `json:"version"`
	Undo    int       `json:"undo"`
	Redo    int       `json:"redo"`
	Cell    *CellView `json:"cell,omitempty"`
}

// New creates an engine with fixed worksheet dimensions. The browser UI grows
// its rendered grid from State.Rows / State.Cols, and the server currently asks
// for 40x26. Rows and columns beyond MaxRows/MaxCols are rejected by
// ParseCoord.
func New(rows, cols int) *Engine {
	if rows <= 0 {
		rows = 64
	}
	if cols <= 0 {
		cols = 64
	}
	if rows > MaxRows {
		rows = MaxRows
	}
	if cols > MaxCols {
		cols = MaxCols
	}
	e := &Engine{
		rows:    rows,
		cols:    cols,
		cells:   map[Coord]*cell{},
		history: nil,
		redo:    nil,
	}
	e.recalc()
	return e
}

// Dimensions returns rows and columns of the sheet.
func (e *Engine) Dimensions() (int, int) {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.rows, e.cols
}

func parseInputText(raw string) (*cell, error) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return nil, nil
	}
	explicit := strings.HasPrefix(trimmed, "=")
	upper := strings.ToUpper(trimmed)
	bareSeq := !explicit && strings.HasPrefix(upper, "SEQ(")
	if explicit || bareSeq {
		pf := parseFormula(trimmed)
		if pf.kind == formulaError {
			return nil, fmt.Errorf("无法解析公式：%s", pf.errText)
		}
		return &cell{input: trimmed, kind: inputFormula, formula: pf}, nil
	}
	if n, err := strconv.ParseInt(trimmed, 10, 64); err == nil {
		return &cell{input: strconv.FormatInt(n, 10), kind: inputValue, value: n}, nil
	}
	// Bare A1 references and arithmetic are also accepted as formulas, so the
	// engine can be driven without the leading '=' introduced by the UI.
	pf := parseFormula(trimmed)
	if pf.kind == formulaError {
		return nil, fmt.Errorf("只支持整数常量或公式：%s", pf.errText)
	}
	return &cell{input: trimmed, kind: inputFormula, formula: pf}, nil
}

func (e *Engine) pushHistory() {
	snap := snapshot{cells: make(map[Coord]cell, len(e.cells))}
	for k, v := range e.cells {
		snap.cells[k] = *v
	}
	e.history = append(e.history, snap)
	if len(e.history) > 500 {
		e.history = e.history[len(e.history)-500:]
	}
	e.redo = nil
}

func (e *Engine) restore(snap snapshot) {
	e.cells = map[Coord]*cell{}
	for k, v := range snap.cells {
		cp := v
		e.cells[k] = &cp
	}
}

func (e *Engine) snapshotNow() snapshot {
	snap := snapshot{cells: make(map[Coord]cell, len(e.cells))}
	for k, v := range e.cells {
		snap.cells[k] = *v
	}
	return snap
}

func (e *Engine) inBounds(c Coord) bool {
	return c.Row >= 1 && c.Row <= e.rows && c.Col >= 1 && c.Col <= e.cols
}

func outcomeForError(code, message, source string, e *Engine) ActionOutcome {
	return ActionOutcome{OK: false, Code: code, Message: message, Source: source, Version: e.version, Undo: len(e.history), Redo: len(e.redo)}
}

// SetCell stores an integer or a formula at addr. Formula and array atomicity
// are handled by recalc, which always builds a fresh derived state.
func (e *Engine) SetCell(addr, raw string) ActionOutcome {
	e.mu.Lock()
	defer e.mu.Unlock()
	coord, err := ParseCoord(addr)
	if err != nil {
		return outcomeForError("bad-address", err.Error(), "", e)
	}
	if !e.inBounds(coord) {
		return outcomeForError("out-of-bounds", fmt.Sprintf("%s 超出工作表范围", coord.Address()), "", e)
	}
	if strings.TrimSpace(raw) == "" {
		return e.clearLocked(coord)
	}
	nc, err := parseInputText(raw)
	if err != nil {
		return outcomeForError("bad-input", err.Error(), "", e)
	}
	if owner, ok := e.owners[coord]; ok && owner != coord {
		// Result cells are never writable directly, no matter the content. The
		// only way to change them is through their source cell.
		view := e.views[owner]
		out := outcomeForError("result-cell", fmt.Sprintf("%s 是 %s 溢出的结果格，不能直接编辑；请编辑源格 %s", coord.Address(), owner.Address(), owner.Address()), owner.Address(), e)
		out.Cell = &view
		return out
	}
	if old, ok := e.cells[coord]; ok && old.input == nc.input {
		view, _ := e.viewOf(coord)
		out := e.successOutcome(nil)
		out.Cell = &view
		return out
	}
	e.pushHistory()
	e.nextRev++
	nc.rev = e.nextRev
	e.cells[coord] = nc
	e.version++
	e.recalc()
	return e.finishOutcome()
}

// ClearCell removes any input at addr. Derived array result cells may not be
// cleared directly; the caller is pointed at the array source.
func (e *Engine) ClearCell(addr string) ActionOutcome {
	e.mu.Lock()
	defer e.mu.Unlock()
	coord, err := ParseCoord(addr)
	if err != nil {
		return outcomeForError("bad-address", err.Error(), "", e)
	}
	if !e.inBounds(coord) {
		return outcomeForError("out-of-bounds", fmt.Sprintf("%s 超出工作表范围", coord.Address()), "", e)
	}
	return e.clearLocked(coord)
}

func (e *Engine) clearLocked(coord Coord) ActionOutcome {
	if owner, ok := e.owners[coord]; ok && owner != coord {
		view := e.views[owner]
		out := outcomeForError("result-cell", fmt.Sprintf("%s 是 %s 溢出的结果格，不能直接删除；请编辑源格 %s", coord.Address(), owner.Address(), owner.Address()), owner.Address(), e)
		out.Cell = &view
		return out
	}
	if _, ok := e.cells[coord]; !ok {
		view, _ := e.viewOf(coord)
		out := e.successOutcome(nil)
		out.Cell = &view
		return out
	}
	e.pushHistory()
	delete(e.cells, coord)
	e.version++
	e.recalc()
	return e.finishOutcome()
}

// MoveCell moves the input at from to to. For a SEQ source the entire intended
// rectangle is validated and the spill follows the source. Absolute references
// are never rewritten. The move is all-or-nothing.
func (e *Engine) MoveCell(fromAddr, toAddr string) ActionOutcome {
	e.mu.Lock()
	defer e.mu.Unlock()
	from, err := ParseCoord(fromAddr)
	if err != nil {
		return outcomeForError("bad-address", err.Error(), "", e)
	}
	to, err := ParseCoord(toAddr)
	if err != nil {
		return outcomeForError("bad-address", err.Error(), "", e)
	}
	if !e.inBounds(from) || !e.inBounds(to) {
		return outcomeForError("out-of-bounds", "移动地址超出工作表范围", "", e)
	}
	if from == to {
		view, _ := e.viewOf(from)
		out := e.successOutcome(nil)
		out.Cell = &view
		return out
	}
	if owner, ok := e.owners[from]; ok && owner != from {
		view := e.views[owner]
		out := outcomeForError("result-cell", fmt.Sprintf("%s 是 %s 溢出的结果格，不能移动；请移动源格 %s", from.Address(), owner.Address(), owner.Address()), owner.Address(), e)
		out.Cell = &view
		return out
	}
	src, ok := e.cells[from]
	if !ok {
		return outcomeForError("empty-source", fmt.Sprintf("%s 没有内容可移动", from.Address()), "", e)
	}
	// An existing array source moves together with its spill. The source rect is
	// capped by SEQUENCE's 32x32 limit. A plain value or scalar formula moves as
	// a single cell and its absolute references are not rewritten.
	srcRows, srcCols := 1, 1
	if src.kind == inputFormula && src.formula.kind == formulaSeq {
		srcRows, srcCols = src.formula.rows, src.formula.cols
	}
	if to.Row+srcRows-1 > e.rows || to.Col+srcCols-1 > e.cols {
		return outcomeForError("out-of-bounds", fmt.Sprintf("目标区域 %s (%dx%d) 超出工作表范围", to.Address(), srcRows, srcCols), "", e)
	}
	// Preflight the entire intended target rectangle before changing anything.
	// Overflow results are checked through owners (a result cell has no input
	// entry), and authored values/sources through cells.
	for r := 0; r < srcRows; r++ {
		for c := 0; c < srcCols; c++ {
			target := Coord{Row: to.Row + r, Col: to.Col + c}
			if target.inRect(from, srcRows, srcCols) {
				continue // vacated by this same move
			}
			if owner, ok := e.owners[target]; ok {
				return outcomeForError("blocked-target", fmt.Sprintf("目标区域包含数组结果格 %s（源格 %s）", target.Address(), owner.Address()), owner.Address(), e)
			}
			if _, ok := e.cells[target]; ok {
				// Another array source or plain input is a blocker; report its
				// address so the user can resolve it.
				return outcomeForError("blocked-target", fmt.Sprintf("目标区域包含已有内容的单元格 %s", target.Address()), "", e)
			}
		}
	}
	e.pushHistory()
	delete(e.cells, from)
	cp := *src
	e.nextRev++
	cp.rev = e.nextRev
	e.cells[to] = &cp
	e.version++
	e.recalc()
	return e.finishOutcome()
}

func (e *Engine) Undo() ActionOutcome {
	e.mu.Lock()
	defer e.mu.Unlock()
	if len(e.history) == 0 {
		return outcomeForError("nothing-to-undo", "没有可撤销的操作", "", e)
	}
	cur := e.snapshotNow()
	last := e.history[len(e.history)-1]
	e.history = e.history[:len(e.history)-1]
	e.redo = append(e.redo, cur)
	if len(e.redo) > 500 {
		e.redo = e.redo[len(e.redo)-500:]
	}
	e.restore(last)
	e.version++
	e.recalc()
	return e.finishOutcome()
}

func (e *Engine) Redo() ActionOutcome {
	e.mu.Lock()
	defer e.mu.Unlock()
	if len(e.redo) == 0 {
		return outcomeForError("nothing-to-redo", "没有可重做的操作", "", e)
	}
	cur := e.snapshotNow()
	last := e.redo[len(e.redo)-1]
	e.redo = e.redo[:len(e.redo)-1]
	e.history = append(e.history, cur)
	if len(e.history) > 500 {
		e.history = e.history[len(e.history)-500:]
	}
	e.restore(last)
	e.version++
	e.recalc()
	return e.finishOutcome()
}

func (e *Engine) successOutcome(changed []string) ActionOutcome {
	return ActionOutcome{OK: true, Changed: changed, Version: e.version, Undo: len(e.history), Redo: len(e.redo)}
}

func (e *Engine) finishOutcome() ActionOutcome {
	out := e.successOutcome(nil)
	return out
}

func (e *Engine) viewOf(c Coord) (CellView, bool) {
	if v, ok := e.views[c]; ok {
		return v, true
	}
	return CellView{Address: c.Address(), Kind: "empty", Text: ""}, false
}

// Cell returns a single rendered cell, including empty cells.
func (e *Engine) Cell(addr string) (CellView, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	c, err := ParseCoord(addr)
	if err != nil {
		return CellView{}, err
	}
	v, _ := e.viewOf(c)
	return v, nil
}

// State renders the complete workbook.
func (e *Engine) State() State {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.stateLocked()
}

func (e *Engine) stateLocked() State {
	out := State{Rows: e.rows, Cols: e.cols, Cells: map[string]CellView{}, Arrays: []ArrayView{}, Version: e.version, Undo: len(e.history), Redo: len(e.redo)}
	for _, c := range e.sortedViewCoords() {
		out.Cells[c.Address()] = e.views[c]
	}
	for _, c := range e.sortedInputCoords() {
		if _, exists := out.Cells[c.Address()]; exists {
			continue
		}
		// A source that disappeared from views (for example after a removal)
		// still appears as empty so clients can clear the cell deterministically.
		out.Cells[c.Address()] = CellView{Address: c.Address(), Kind: "empty", Text: ""}
	}
	for _, c := range e.sortedArrayCoords() {
		rec := e.arrays[c]
		state := "blocked"
		if rec.published {
			state = "published"
		}
		out.Arrays = append(out.Arrays, ArrayView{Source: c.Address(), Rows: rec.rows, Cols: rec.cols, State: state, Blockers: rec.blockers})
	}
	return out
}

func (e *Engine) sortedInputCoords() []Coord {
	out := make([]Coord, 0, len(e.cells))
	for c := range e.cells {
		out = append(out, c)
	}
	sort.Sort(sortedAddr(out))
	return out
}

func (e *Engine) sortedViewCoords() []Coord {
	out := make([]Coord, 0, len(e.views))
	for c := range e.views {
		out = append(out, c)
	}
	sort.Sort(sortedAddr(out))
	return out
}

func (e *Engine) sortedArrayCoords() []Coord {
	out := make([]Coord, 0, len(e.arrays))
	for c := range e.arrays {
		out = append(out, c)
	}
	// Existing arrays claim their rectangles first. A later array that would
	// cover an existing spill sees those result cells as blockers. The one
	// exception is geometric: whichever rectangle contains the other's *source*
	// loses, because result cells may never overwrite authored input.
	sort.Slice(out, func(i, j int) bool {
		ri, rj := e.cells[out[i]].rev, e.cells[out[j]].rev
		if ri != rj {
			return ri < rj
		}
		return compareCoord(out[i], out[j]) < 0
	})
	return out
}

// ExportInputs returns the authored workbook content (not derived spills).
func (e *Engine) ExportInputs() map[string]string {
	e.mu.Lock()
	defer e.mu.Unlock()
	out := map[string]string{}
	for _, c := range e.sortedInputCoords() {
		out[c.Address()] = e.cells[c].input
	}
	return out
}

// LoadInputs replaces the authored workbook. All entries are validated before
// any existing content is touched.
func (e *Engine) LoadInputs(inputs map[string]string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.loadInputsLocked(inputs)
}

func (e *Engine) loadInputsLocked(inputs map[string]string) error {
	newCells := map[Coord]*cell{}
	addrList := make([]string, 0, len(inputs))
	for addr := range inputs {
		addrList = append(addrList, addr)
	}
	// Deterministic revision order for saved workbooks: earlier rows win when
	// two saved arrays would otherwise compete for the same rectangle.
	sort.Slice(addrList, func(i, j int) bool {
		ci, errI := ParseCoord(addrList[i])
		cj, errJ := ParseCoord(addrList[j])
		if errI == nil && errJ == nil {
			if compareCoord(ci, cj) != 0 {
				return compareCoord(ci, cj) < 0
			}
		}
		return addrList[i] < addrList[j]
	})
	for _, addr := range addrList {
		raw := inputs[addr]
		c, err := ParseCoord(addr)
		if err != nil {
			return fmt.Errorf("%s: %w", addr, err)
		}
		if !e.inBounds(c) {
			return fmt.Errorf("%s 超出工作表范围", addr)
		}
		nc, err := parseInputText(raw)
		if err != nil {
			return fmt.Errorf("%s: %w", addr, err)
		}
		if nc != nil {
			e.nextRev++
			nc.rev = e.nextRev
			newCells[c] = nc
		}
	}
	e.cells = newCells
	e.history = nil
	e.redo = nil
	e.version++
	e.recalc()
	return nil
}

// recalc rebuilds every piece of derived state from authored inputs. This is
// the single place that publishes arrays, so released spills can never leave
// ghost ownership behind.
func (e *Engine) recalc() {
	e.arrays = map[Coord]*arrayRec{}
	e.owners = map[Coord]Coord{}
	e.numbers = map[Coord]int64{}
	e.scalars = map[Coord]scalarResult{}
	e.views = map[Coord]CellView{}

	// 1. Discover all SEQ sources and their intended rectangles.
	for _, c := range e.sortedInputCoords() {
		cl := e.cells[c]
		if cl.kind == inputFormula && cl.formula.kind == formulaSeq {
			e.arrays[c] = &arrayRec{rows: cl.formula.rows, cols: cl.formula.cols, start: cl.formula.start}
		}
	}

	// 2. Publish arrays in authored order. A rectangle is atomic: all of its
	// cells are claimed or none are. Existing arrays claim first; a later one
	// that would cover an existing result sees that result as a blocker.
	arrayCoords := e.sortedArrayCoords()
	for _, anchor := range arrayCoords {
		rec := e.arrays[anchor]
		rec.published = false
		rec.blocked = false
		rec.blockers = nil
		targetCoords := make(map[Coord]bool, rec.rows*rec.cols)
		for r := 0; r < rec.rows; r++ {
			for c := 0; c < rec.cols; c++ {
				targetCoords[Coord{Row: anchor.Row + r, Col: anchor.Col + c}] = true
			}
		}
		if anchor.Row+rec.rows-1 > e.rows || anchor.Col+rec.cols-1 > e.cols {
			rec.blocked = true
			rec.blockers = []string{fmt.Sprintf("工作表边界（需要到 %s）", Coord{Row: anchor.Row + rec.rows - 1, Col: anchor.Col + rec.cols - 1}.Address())}
			continue
		}
		seen := map[string]bool{}
		addBlocker := func(addr string) {
			if !seen[addr] {
				seen[addr] = true
				rec.blockers = append(rec.blockers, addr)
			}
		}
		// A source cell of any array, handwritten value or scalar formula that
		// already sits inside this rectangle always blocks. (The new source's
		// cell is inserted before recalc, so the old array yields here.)
		for _, c := range e.sortedInputCoords() {
			if c == anchor || !targetCoords[c] {
				continue
			}
			addBlocker(c.Address())
		}
		// Result cells of arrays that already published their rectangle.
		for _, otherAnchor := range arrayCoords {
			if otherAnchor == anchor {
				continue
			}
			other := e.arrays[otherAnchor]
			if !other.published {
				continue
			}
			// A foreign source inside our rectangle is already reported above;
			// its derived cells cannot be cited as separate blockers.
			if targetCoords[otherAnchor] {
				continue
			}
			for r := 0; r < other.rows; r++ {
				for c := 0; c < other.cols; c++ {
					cell := Coord{Row: otherAnchor.Row + r, Col: otherAnchor.Col + c}
					if targetCoords[cell] {
						addBlocker(cell.Address())
					}
				}
			}
		}
		if len(rec.blockers) > 0 {
			rec.blocked = true
			sort.Strings(rec.blockers)
			continue
		}
		rec.published = true
		for r := 0; r < rec.rows; r++ {
			for c := 0; c < rec.cols; c++ {
				cell := Coord{Row: anchor.Row + r, Col: anchor.Col + c}
				e.owners[cell] = anchor
				e.numbers[cell] = rec.start + int64(r*rec.cols+c)
			}
		}
	}

	// 3. Evaluate scalar formulas. SEQ carries no dependencies, so the scalar
	// graph is self-contained. Recursive memoization detects cycles; results
	// are only copied into views after the whole pass succeeds.
	state := map[Coord]uint8{}
	for _, c := range e.sortedInputCoords() {
		cl := e.cells[c]
		if cl.kind == inputFormula && cl.formula.kind == formulaScalar {
			e.evalScalar(c, state)
		}
	}

	// 4. Build views from the fresh derived state.
	e.buildViews()
}

func (e *Engine) evalScalar(c Coord, state map[Coord]uint8) scalarResult {
	if res, ok := e.scalars[c]; ok {
		return res
	}
	switch state[c] {
	case 1:
		return scalarResult{status: scalarCycle, msg: "循环依赖"}
	case 2:
		if res, ok := e.scalars[c]; ok {
			return res
		}
	}
	cl := e.cells[c]
	if cl == nil || cl.kind != inputFormula || cl.formula.kind != formulaScalar {
		return scalarResult{status: scalarOK, num: 0}
	}
	state[c] = 1
	res := e.evalExpr(cl.formula.scalar, state)
	state[c] = 2
	e.scalars[c] = res
	return res
}

func (e *Engine) evalExpr(x expr, state map[Coord]uint8) scalarResult {
	switch v := x.(type) {
	case *litExpr:
		return scalarResult{status: scalarOK, num: v.value}
	case *negExpr:
		r := e.evalExpr(v.x, state)
		if r.status != scalarOK {
			return r
		}
		if r.num == math.MinInt64 {
			return scalarResult{status: scalarError, msg: "整数溢出"}
		}
		return scalarResult{status: scalarOK, num: -r.num}
	case *binExpr:
		left := e.evalExpr(v.left, state)
		if left.status != scalarOK {
			return left
		}
		right := e.evalExpr(v.right, state)
		if right.status != scalarOK {
			return right
		}
		var (
			n  int64
			ok bool
		)
		switch v.op {
		case '+':
			n, ok = addInt64(left.num, right.num)
		case '-':
			n, ok = subInt64(left.num, right.num)
		case '*':
			n, ok = mulInt64(left.num, right.num)
		default:
			return scalarResult{status: scalarError, msg: "未知运算符"}
		}
		if !ok {
			return scalarResult{status: scalarError, msg: "整数溢出"}
		}
		return scalarResult{status: scalarOK, num: n}
	case *refExpr:
		return e.evalRef(v.coord, state)
	default:
		return scalarResult{status: scalarError, msg: "无法计算表达式"}
	}
}

func (e *Engine) evalRef(c Coord, state map[Coord]uint8) scalarResult {
	if cl, ok := e.cells[c]; ok {
		switch cl.kind {
		case inputValue:
			return scalarResult{status: scalarOK, num: cl.value}
		case inputFormula:
			// References to a scalar formula source can create dependency cycles.
			if cl.formula.kind == formulaScalar {
				if res, ok := e.scalars[c]; ok {
					return res
				}
				return e.evalScalar(c, state)
			}
		}
	}
	if _, ok := e.owners[c]; ok {
		return scalarResult{status: scalarOK, num: e.numbers[c]}
	}
	// Empty cells, released spill cells and blocked/cyclic sources read as 0.
	return scalarResult{status: scalarOK, num: 0}
}

func (e *Engine) buildViews() {
	for _, c := range e.sortedInputCoords() {
		cl := e.cells[c]
		v := CellView{Address: c.Address(), Input: cl.input}
		switch cl.kind {
		case inputValue:
			n := cl.value
			v.Kind = "value"
			v.Value = &n
			v.Text = strconv.FormatInt(n, 10)
		case inputFormula:
			if cl.formula.kind == formulaSeq {
				rec := e.arrays[c]
				v.Formula = cl.input
				v.Rows = rec.rows
				v.Cols = rec.cols
				if rec.blocked {
					v.Kind = "blocked"
					v.Blockers = rec.blockers
					v.Text = "阻挡" + strings.Join(rec.blockers, ",")
				} else {
					v.Kind = "array"
					n := e.numbers[c]
					v.Value = &n
					v.Text = strconv.FormatInt(n, 10)
					v.Source = c.Address()
				}
			} else {
				v.Formula = cl.input
				res := e.scalars[c]
				switch res.status {
				case scalarOK:
					n := res.num
					v.Kind = "formula"
					v.Value = &n
					v.Text = strconv.FormatInt(n, 10)
				case scalarCycle:
					v.Kind = "cycle"
					v.Text = "#CYCLE"
					v.Error = res.msg
				case scalarError:
					v.Kind = "error"
					v.Text = "#ERROR"
					v.Error = res.msg
				}
			}
		}
		e.views[c] = v
	}
	for cell, anchor := range e.owners {
		if cell == anchor {
			continue
		}
		n := e.numbers[cell]
		v := CellView{
			Address: cell.Address(),
			Kind:    "array-result",
			Text:    strconv.FormatInt(n, 10),
			Value:   &n,
			Source:  anchor.Address(),
		}
		e.views[cell] = v
	}
}

func addInt64(a, b int64) (int64, bool) {
	s := a + b
	if b > 0 && s < a || b < 0 && s > a {
		return 0, false
	}
	return s, true
}

func subInt64(a, b int64) (int64, bool) {
	d := a - b
	if b < 0 && d < a || b > 0 && d > a {
		return 0, false
	}
	return d, true
}

func mulInt64(a, b int64) (int64, bool) {
	if a == 0 || b == 0 {
		return 0, true
	}
	p := a * b
	if p/b != a || a == math.MinInt64 && b == -1 || b == math.MinInt64 && a == -1 {
		return 0, false
	}
	return p, true
}

// StateJSON is used by the CLI and tests.
func (e *Engine) StateJSON() ([]byte, error) {
	return json.MarshalIndent(e.State(), "", "  ")
}
