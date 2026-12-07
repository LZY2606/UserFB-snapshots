package engine

// Session glues a workbook to its history and exposes every user-level
// action the browser can request. All mutations are transactional: parse
// failures, failed moves and cyclic formulas leave the workbook as it was.
//
// Transaction protocol: Snapshot -> mutate -> verify (arrays settled, no
// untracked ownership) -> commit or Restore. Verification is cheap and runs
// after every action, so a sequence of actions cannot leave ghost claims.

import (
	"fmt"
)

type Session struct {
	book    *Book
	history *History
}

func NewSession() *Session {
	return &Session{book: NewBook(), history: NewHistory()}
}

func (s *Session) Book() *Book       { return s.book }
func (s *Session) History() *History { return s.history }

// EditResult is the response for any user action.
type EditResult struct {
	OK      bool   `json:"ok"`
	Message string `json:"message,omitempty"`
	Label   string `json:"label,omitempty"`
}

// Reset discards the workbook and history and reloads nothing. Callers that
// want the bundled sample call the workbook package after Reset.
func (s *Session) Reset() {
	s.book = NewBook()
	s.history = NewHistory()
}

// Seed writes raw text as workbook data, bypassing the interactive
// result-cell guard. This models opening a workbook file whose stored values
// were written independently of its array formulas: a stored value inside an
// array rectangle therefore yields the blocked state (the source shows the
// blocking address) instead of being refused as an edit. Seeds happen before
// interactive editing and do not touch the undo history.
func (s *Session) Seed(c Coord, raw string) EditResult {
	if !c.Valid() {
		return EditResult{Message: "单元格超出表格范围"}
	}
	if ClassifyInput(raw) == InputInvalid {
		return EditResult{Message: "只能写入整数常量、=公式 或 =SEQ(rows,cols,start)"}
	}
	before := s.book.Snapshot()
	if err := s.book.Apply(c, raw); err != nil {
		return EditResult{Message: err.Error()}
	}
	if err := s.book.VerifyOwnership(); err != nil {
		_ = s.book.Restore(before)
		return EditResult{Message: err.Error()}
	}
	return EditResult{OK: true}
}

// Edit commits raw text at c. Result cells may not be edited directly; the
// rejection names the source so the UI can select it. Rejected edits do not
// touch the book or the history, so the undo stack gains no phantom step.
func (s *Session) Edit(c Coord, raw string) EditResult {
	if !c.Valid() {
		return EditResult{Message: "单元格超出表格范围"}
	}
	// A published result cell belongs to its source: no non-empty value, no
	// clear, and no scalar formula may land there directly. The rejection
	// names the source so the UI can select it, and nothing is written, so
	// the undo stack gains no phantom step.
	if source, ok := s.book.OwnedResultAt(c); ok {
		return EditResult{Message: fmt.Sprintf("%s 是数组结果格，不能直接编辑；请选中源格 %s 修改", c, source)}
	}
	kind := ClassifyInput(raw)
	if kind == InputInvalid {
		return EditResult{Message: "只能输入整数常量、=公式 或 =SEQ(rows,cols,start)"}
	}
	before := s.book.Snapshot()
	if err := s.book.Apply(c, raw); err != nil {
		return EditResult{Message: err.Error()}
	}
	if err := s.book.VerifyOwnership(); err != nil {
		_ = s.book.Restore(before)
		return EditResult{Message: err.Error()}
	}
	after := s.book.Snapshot()
	label := fmt.Sprintf("编辑 %s", c)
	if raw == "" {
		label = fmt.Sprintf("清除 %s", c)
	}
	s.history.Push(Op{Kind: "edit", Label: label, Before: before, After: after})
	return EditResult{OK: true, Label: label}
}

// Move commits a cell move: array source -> array move, anything else ->
// plain cell move.
func (s *Session) Move(from, dst Coord) EditResult {
	if !from.Valid() || !dst.Valid() {
		return EditResult{Message: "单元格超出表格范围"}
	}
	if source, ok := s.book.SourceOf(from); ok {
		return EditResult{Message: fmt.Sprintf("%s 是数组结果格，不能直接移动；源格是 %s", from, source)}
	}
	before := s.book.Snapshot()
	var err error
	if _, ok := s.book.Meta(from); ok {
		err = s.moveSource(from, dst)
	} else {
		err = s.movePlain(from, dst)
	}
	if err != nil {
		_ = s.book.Restore(before)
		return EditResult{Message: err.Error()}
	}
	if verr := s.book.VerifyOwnership(); verr != nil {
		_ = s.book.Restore(before)
		return EditResult{Message: verr.Error()}
	}
	after := s.book.Snapshot()
	label := fmt.Sprintf("移动 %s 到 %s", from, dst)
	s.history.Push(Op{Kind: "move", Label: label, Before: before, After: after})
	return EditResult{OK: true, Label: label}
}

// moveSource moves an array source with its formula. The whole target
// rectangle is checked before the original array is touched: cells released
// by the array itself count as free, but a manual value, another source or
// another live array blocks the move as a whole and leaves the original
// rectangle intact.
func (s *Session) moveSource(from, dst Coord) error {
	meta, _ := s.book.Meta(from)
	if from == dst {
		return fmt.Errorf("源格已经在目标位置")
	}
	if blocker, reason, ok := s.book.PlacementFree(from, dst, meta.Spec); !ok {
		return fmt.Errorf("目标区域 %s 被%s %s 占用，移动取消，原数组保持不变", dst, reason, blocker)
	}
	// Atomic commit: remove the source (releasing its area), place it at the
	// destination, and recalculate once more for the new claim.
	s.book.applyMoveSource(from, dst, meta)
	return nil
}

// applyMoveSource is the mutating half of a move; it runs only after
// PlacementFree confirmed the whole target rectangle is free.
func (b *Book) applyMoveSource(from, dst Coord, meta Meta) {
	delete(b.metas, from)
	if b.at(from).kind == kindSource {
		*b.at(from) = cell{}
	}
	b.metas[dst] = &Meta{Spec: meta.Spec, Raw: meta.Raw, Text: meta.Text}
	*b.at(dst) = cell{kind: kindSource}
	_ = b.Recalculate()
}

// movePlain moves a non-source cell. An occupied destination (including an
// array result cell) rejects the move as a whole.
func (s *Session) movePlain(from, dst Coord) error {
	if from == dst {
		return fmt.Errorf("原地移动没有意义")
	}
	k := *s.book.at(from)
	if k.kind == kindEmpty {
		return fmt.Errorf("起点单元格为空")
	}
	dest := s.book.at(dst)
	if dest.kind != kindEmpty {
		if src, ok := s.book.SourceOf(dst); ok {
			return fmt.Errorf("目标单元格 %s 是 %s 的数组结果格", dst, src)
		}
		if s.book.IsSource(dst) {
			return fmt.Errorf("目标单元格 %s 是数组源格", dst)
		}
		return fmt.Errorf("目标单元格 %s 已有内容", dst)
	}
	s.book.moveState(from, dst)
	return s.book.Recalculate()
}

// Undo reverts the most recent committed action.
func (s *Session) Undo() EditResult {
	if !s.history.CanUndo() {
		return EditResult{Message: "没有可撤销的操作"}
	}
	op, err := s.history.Undo(s.book)
	if err != nil {
		return EditResult{Message: err.Error()}
	}
	if verr := s.book.VerifyOwnership(); verr != nil {
		return EditResult{Message: verr.Error()}
	}
	return EditResult{OK: true, Label: op.Label}
}

// Redo reapplies the most recently undone action.
func (s *Session) Redo() EditResult {
	if !s.history.CanRedo() {
		return EditResult{Message: "没有可重做的操作"}
	}
	op, err := s.history.Redo(s.book)
	if err != nil {
		return EditResult{Message: err.Error()}
	}
	if verr := s.book.VerifyOwnership(); verr != nil {
		return EditResult{Message: verr.Error()}
	}
	return EditResult{OK: true, Label: op.Label}
}

// ClearCell empties a cell through the normal edit path.
func (s *Session) ClearCell(c Coord) EditResult { return s.Edit(c, "") }
