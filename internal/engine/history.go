package engine

// Undo/redo history for the workbook. Every user-level action (edit, clear,
// array source move) is recorded as an operation holding both the layout
// before and after the action. Undo restores the "before" layout and reruns
// the calculation pass, so no stale array ownership can survive.

import "fmt"

// Layout is a complete serializable copy of everything the user entered.
// Published values are not included; Recalculate derives them.
type Layout struct {
	Cells   map[Coord]CellState `json:"cells"`
	Sources map[Coord]SourceDef `json:"sources"`
}

// CellState is one editable cell.
type CellState struct {
	Kind cellKind
	Text string
}

// SourceDef is one array formula definition.
type SourceDef struct {
	Raw  string  `json:"raw"`
	Spec SeqSpec `json:"spec"`
}

func (b *Book) Snapshot() Layout {
	l := Layout{
		Cells:   make(map[Coord]CellState, len(b.metas)),
		Sources: make(map[Coord]SourceDef, len(b.metas)),
	}
	for r := 1; r <= GridRows; r++ {
		for c := 1; c <= GridCols; c++ {
			coord := Coord{Row: r, Col: c}
			k := b.at(coord)
			switch k.kind {
			case kindManual:
				l.Cells[coord] = CellState{Kind: kindManual, Text: k.text}
			case kindScalar:
				l.Cells[coord] = CellState{Kind: kindScalar, Text: k.text}
			case kindSource:
				meta, ok := b.metas[coord]
				if !ok {
					continue
				}
				l.Cells[coord] = CellState{Kind: kindSource, Text: meta.Text}
				l.Sources[coord] = SourceDef{Raw: meta.Raw, Spec: meta.Spec}
			}
		}
	}
	return l
}

func (b *Book) Restore(l Layout) error {
	// Validate everything before mutating, so a bad layout cannot half-apply.
	for coord, st := range l.Cells {
		if !coord.Valid() {
			return fmt.Errorf("快照含越界坐标 %s", coord)
		}
		switch st.Kind {
		case kindManual:
			if _, err := parseLiteral(st.Text); err != nil {
				return fmt.Errorf("快照含非法手写值：%s", st.Text)
			}
		case kindScalar:
			p, err := ParseFormula(st.Text)
			if err != nil || p.Scalar == nil {
				return fmt.Errorf("快照含非法标量公式：%s", st.Text)
			}
		}
	}
	for coord := range l.Sources {
		if !coord.Valid() {
			return fmt.Errorf("快照含越界源格 %s", coord)
		}
		if _, ok := l.Cells[coord]; !ok {
			return fmt.Errorf("源格 %s 缺少单元格状态", coord)
		}
	}
	// Clear everything, then rebuild from the snapshot.
	for r := 0; r < GridRows; r++ {
		for c := 0; c < GridCols; c++ {
			b.cells[r][c] = cell{}
		}
	}
	b.metas = make(map[Coord]*Meta, len(l.Sources))
	for coord, def := range l.Sources {
		text := def.Raw
		if len(text) > 0 && text[0] == '=' {
			text = text[1:]
		}
		b.metas[coord] = &Meta{Text: text, Spec: def.Spec, Raw: def.Raw}
	}
	for coord, st := range l.Cells {
		k := b.at(coord)
		switch st.Kind {
		case kindManual:
			n, err := parseLiteral(st.Text)
			if err != nil {
				return err
			}
			*k = cell{kind: kindManual, text: st.Text, val: n}
		case kindScalar:
			*k = cell{kind: kindScalar, text: st.Text}
		case kindSource:
			*k = cell{kind: kindSource}
		}
	}
	return b.Recalculate()
}

// Op is one undoable action. Kinds currently recorded: "edit" (Apply/Clear),
// "move" (moving a source cell).
type Op struct {
	Kind   string `json:"kind"`
	Label  string `json:"label"`
	Before Layout `json:"-"`
	After  Layout `json:"-"`
}

// History is a linear do/redo stack.
type History struct {
	entries []Op
	index   int // number of entries currently applied
}

func NewHistory() *History { return &History{} }

func (h *History) Push(op Op) {
	h.entries = append(h.entries[:h.index], op)
	h.index++
}

func (h *History) CanUndo() bool { return h.index > 0 }
func (h *History) CanRedo() bool { return h.index < len(h.entries) }

func (h *History) Undo(b *Book) (Op, error) {
	if !h.CanUndo() {
		return Op{}, fmt.Errorf("没有可撤销的操作")
	}
	op := h.entries[h.index-1]
	if err := b.Restore(op.Before); err != nil {
		return Op{}, err
	}
	h.index--
	return op, nil
}

func (h *History) Redo(b *Book) (Op, error) {
	if !h.CanRedo() {
		return Op{}, fmt.Errorf("没有可重做的操作")
	}
	op := h.entries[h.index]
	if err := b.Restore(op.After); err != nil {
		return Op{}, err
	}
	h.index++
	return op, nil
}

// Len is the number of undoable entries.
func (h *History) Len() int { return len(h.entries) }

// Applied is the number of entries in effect.
func (h *History) Applied() int { return h.index }
