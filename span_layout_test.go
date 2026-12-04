package tview_test

import (
	"fmt"
	"testing"

	"github.com/gdamore/tcell/v2"
	"github.com/rivo/tview"
	"github.com/rivo/tview/task_support/taskcheck"
)

// --- small helpers ---------------------------------------------------------

func spanTestScreen(t *testing.T, w, h int) tcell.SimulationScreen {
	t.Helper()
	s := tcell.NewSimulationScreen("")
	if err := s.Init(); err != nil {
		t.Fatalf("SimulationScreen init: %v", err)
	}
	s.SetSize(w, h)
	t.Cleanup(s.Fini)
	return s
}

func spanRune(s tcell.Screen, x, y int) rune {
	ch, _, _, _ := s.GetContent(x, y)
	return ch
}

func spanColors(s tcell.Screen, x, y int) (fg, bg tcell.Color) {
	_, _, style, _ := s.GetContent(x, y)
	fg, bg, _ = style.Decompose()
	return fg, bg
}

func spanRowString(s tcell.Screen, x, y, n int) string {
	runes := make([]rune, 0, n)
	for i := 0; i < n; i++ {
		runes = append(runes, spanRune(s, x+i, y))
	}
	return string(runes)
}

func spanSendKey(table *tview.Table, key tcell.Key, r rune) {
	table.InputHandler()(tcell.NewEventKey(key, r, tcell.ModNone), func(tview.Primitive) {})
}

func spanClick(table *tview.Table, x, y int) bool {
	event := tcell.NewEventMouse(x, y, tcell.ButtonPrimary, tcell.ModNone)
	consumed, _ := table.MouseHandler()(tview.MouseLeftClick, event, func(tview.Primitive) {})
	return consumed
}

// spanGeometryTable builds the shared fixture used by TestSpanGeometry:
// widths {4,6,10}, a 2x2 span anchor at (1,1), a wrapping row-span-like
// growth cell at (3,1) and ordinary cells around it.
func spanGeometryTable() (*tview.Table, *tview.TableCell) {
	table := tview.NewTable()
	table.SetSpanColumns([]int{4, 6, 10})
	table.SetRect(0, 0, 70, 24)

	table.SetCellSimple(0, 0, "ID")
	table.SetCellSimple(0, 1, "NAME")
	table.SetCellSimple(0, 2, "NOTE")
	table.SetCellSimple(1, 0, "p1")
	table.SetCellSimple(2, 0, "p2")
	table.SetCellSimple(3, 0, "p3")

	merged := tview.NewTableCell("GROUPSPAN1234567").
		SetSpan(2, 2).
		SetTextColor(tcell.ColorRed).
		SetBackgroundColor(tcell.ColorDarkBlue)
	table.SetCell(1, 1, merged)
	// Original content at covered positions must remain in the content.
	table.SetCell(1, 2, tview.NewTableCell("OLD12"))
	table.SetCell(2, 1, tview.NewTableCell("OLD21"))
	table.SetCell(2, 2, tview.NewTableCell("OLD22"))

	table.SetCell(3, 1, tview.NewTableCell("abcdefghijklmn"))
	table.SetCellSimple(3, 2, "tail")
	return table, merged
}

// --- TestSpanGeometry ------------------------------------------------------

// TestSpanGeometry verifies the full logical geometry of simultaneous row and
// column spans: grid placement, canceled interior lines, junction runes
// chosen from surviving segments, WordWrap-driven row growth, screen
// characters/colors, CellAt hit normalization and content retention.
func TestSpanGeometry(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		check := c.Check
		screen := spanTestScreen(t, 70, 24)
		table, merged := spanGeometryTable()
		table.Draw(screen)

		// Outer frame occupies one cell around the whole grid.
		check(spanRune(screen, 0, 0) == tview.Borders.TopLeft, "top-left outer corner, got %q", spanRune(screen, 0, 0))
		check(spanRune(screen, 23, 0) == tview.Borders.TopRight, "top-right outer corner, got %q", spanRune(screen, 23, 0))
		check(spanRune(screen, 0, 10) == tview.Borders.BottomLeft, "bottom-left outer corner, got %q", spanRune(screen, 0, 10))
		check(spanRune(screen, 23, 10) == tview.Borders.BottomRight, "bottom-right outer corner, got %q", spanRune(screen, 23, 10))

		// Header and name column text sits at the computed logical positions.
		check(spanRowString(screen, 1, 1, 2) == "ID", "header ID row, got %q", spanRowString(screen, 1, 1, 2))
		check(spanRowString(screen, 6, 1, 4) == "NAME", "header NAME row, got %q", spanRowString(screen, 6, 1, 4))
		check(spanRowString(screen, 13, 1, 4) == "NOTE", "header NOTE row, got %q", spanRowString(screen, 13, 1, 4))
		check(spanRowString(screen, 1, 3, 2) == "p1", "name cell p1, got %q", spanRowString(screen, 1, 3, 2))
		check(spanRowString(screen, 1, 5, 2) == "p2", "name cell p2, got %q", spanRowString(screen, 1, 5, 2))
		check(spanRowString(screen, 1, 7, 2) == "p3", "name cell p3, got %q", spanRowString(screen, 1, 7, 2))

		// The 2x2 anchor's text is wrapped across widths 6+10 plus the one
		// internal separator column (W=17) and printed once from its top-left.
		check(spanRowString(screen, 6, 3, 16) == "GROUPSPAN1234567",
			"merged anchor full text across released gap, got %q", spanRowString(screen, 6, 3, 16))
		// The 17-wide region ends with the released trailing cell as blank.
		check(spanRune(screen, 22, 3) == ' ', "merged width region trailing cell blank, got %q", spanRune(screen, 22, 3))
		// The former internal separator column (x=12) now carries text.
		check(spanRune(screen, 12, 3) == 'P', "released internal column holds text, got %q", spanRune(screen, 12, 3))
		// The canceled internal crossing leaves no cross line through content.
		check(spanRune(screen, 12, 4) == ' ', "canceled internal crossing is blank, got %q", spanRune(screen, 12, 4))
		check(spanRune(screen, 12, 5) == ' ', "merged second row interior is background, got %q", spanRune(screen, 12, 5))

		// Junction runes follow the surviving adjacent segments.
		check(spanRune(screen, 12, 2) == tview.Borders.BottomT, "top-edge/internal-divider junction is BottomT, got %q", spanRune(screen, 12, 2))
		check(spanRune(screen, 5, 4) == tview.Borders.RightT, "span left edge meeting canceled horizontal is RightT, got %q", spanRune(screen, 5, 4))
		check(spanRune(screen, 12, 6) == tview.Borders.TopT, "span bottom edge meeting continuing divider is TopT, got %q", spanRune(screen, 12, 6))
		check(spanRune(screen, 5, 2) == tview.Borders.Cross, "span top-left corner keeps all arms, got %q", spanRune(screen, 5, 2))

		// The 1x1 cell at (3,1) wraps its 14 chars at width 6 into three
		// lines and grows logical row 3 to height 3; the bottom frame moves
		// to y=10 and the last wrapped line lands at y=9.
		check(spanRowString(screen, 6, 7, 6) == "abcdef", "wrap line 1, got %q", spanRowString(screen, 6, 7, 6))
		check(spanRowString(screen, 6, 8, 6) == "ghijkl", "wrap line 2, got %q", spanRowString(screen, 6, 8, 6))
		check(spanRowString(screen, 6, 9, 2) == "mn", "wrap line 3 after row growth, got %q", spanRowString(screen, 6, 9, 2))
		check(spanRune(screen, 8, 10) == tview.Borders.Horizontal, "grown row bottom border at y=10, got %q", spanRune(screen, 8, 10))
		check(spanRowString(screen, 13, 7, 4) == "tail", "ordinary neighbor cell tail, got %q", spanRowString(screen, 13, 7, 4))

		// Colors come from the anchor cell style and the border style.
		fg, bg := spanColors(screen, 6, 3)
		check(fg == tcell.ColorRed && bg == tcell.ColorDarkBlue, "anchor text colors red-on-darkblue, got fg=%v bg=%v", fg, bg)
		fgB, bgB := spanColors(screen, 0, 0)
		check(fgB == tview.Styles.GraphicsColor && bgB == tview.Styles.PrimitiveBackgroundColor,
			"outer border colors, got fg=%v bg=%v", fgB, bgB)
		fgT, bgT := spanColors(screen, 6, 7)
		check(fgT == tview.Styles.PrimaryTextColor && bgT == tview.Styles.PrimitiveBackgroundColor,
			"default cell text colors, got fg=%v bg=%v", fgT, bgT)

		// CellAt maps every text/blank/released position inside the span to
		// the anchor and returns (-1,-1) on frame and surviving separators.
		type hit struct{ x, y, r, c int }
		hits := []hit{
			{12, 3, 1, 1}, // text on a released internal separator column
			{20, 3, 1, 1}, // covered column 2 on the anchor's own text row
			{12, 4, 1, 1}, // released internal crossing
			{10, 5, 1, 1}, // covered (2,1) blank band
			{20, 5, 1, 1}, // covered (2,2)
			{1, 1, 0, 0},  // header text
			{6, 8, 3, 1},  // wrapped cell
			{13, 7, 3, 2}, // tail cell
		}
		for _, h := range hits {
			r, c := table.CellAt(h.x, h.y)
			check(r == h.r && c == h.c, "CellAt(%d,%d)=(%d,%d), want (%d,%d)", h.x, h.y, r, c, h.r, h.c)
		}
		lines := []hit{{5, 3, -1, -1}, {5, 4, -1, -1}, {12, 6, -1, -1}, {0, 0, -1, -1}, {23, 5, -1, -1}, {0, 1, -1, -1}}
		for _, h := range lines {
			r, c := table.CellAt(h.x, h.y)
			check(r == -1 && c == -1, "line CellAt(%d,%d)=(%d,%d) want (-1,-1)", h.x, h.y, r, c)
		}

		// Covered positions keep their original cell objects and text.
		check(table.GetCell(1, 1) == merged, "anchor cell pointer retained")
		check(table.GetCell(1, 2).Text == "OLD12", "covered (1,2) content retained, got %q", table.GetCell(1, 2).Text)
		check(table.GetCell(2, 1).Text == "OLD21", "covered (2,1) content retained, got %q", table.GetCell(2, 1).Text)
		check(table.GetCell(2, 2).Text == "OLD22", "covered (2,2) content retained, got %q", table.GetCell(2, 2).Text)

		// Disabling span layout restores the ordinary grid and the covered
		// cells are rendered as independent cells again.
		table.SetSpanColumns(nil)
		table.Draw(screen)
		gx, gy, gw := table.GetCell(1, 2).GetLastPosition()
		check(gw > 0 && gx == 20 && gy == 1, "ordinary layout positions OLD12 at (20,1) width>0, got (%d,%d,%d)", gx, gy, gw)
		check(spanRune(screen, gx, gy) == 'O', "restored covered cell draws OLD12, got %q", spanRune(screen, gx, gy))
		rr, cc := table.CellAt(gx, gy)
		check(rr == 1 && cc == 2, "ordinary CellAt roundtrip to (1,2), got (%d,%d)", rr, cc)
		check(spanRune(screen, 0, 0) == 'I', "ordinary header text now starts at origin, got %q", spanRune(screen, 0, 0))
		check(spanRune(screen, 12, 6) == ' ', "span junction cleared after disabling, got %q", spanRune(screen, 12, 6))
		check(spanRune(screen, 3, 2) == 'O', "covered OLD21 rendered in ordinary layout, got %q", spanRune(screen, 3, 2))
	})
}

// --- TestSpanInteraction ----------------------------------------------------

// TestSpanInteraction drives the production mouse and keyboard handlers: a
// click on a covered sub-position selects the anchor exactly once and fires
// the anchor Clicked and selectionChanged callbacks with anchor coordinates;
// arrow keys reach the same anchor across full spans, edge movement stops,
// and NotSelectable anchors are skipped as whole cells.
func TestSpanInteraction(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		check := c.Check
		screen := spanTestScreen(t, 60, 20)

		table := tview.NewTable().SetSelectable(true, true)
		table.SetSpanColumns([]int{8, 8, 8})
		table.SetRect(0, 0, 60, 20)

		table.SetCellSimple(0, 0, "H0")
		table.SetCellSimple(0, 1, "H1")
		table.SetCellSimple(0, 2, "H2")
		table.SetCellSimple(1, 0, "L1")
		table.SetCellSimple(2, 0, "L2")
		table.SetCellSimple(3, 0, "L3")
		table.SetCellSimple(3, 2, "END")
		table.SetCell(3, 1, tview.NewTableCell("LOCKED").SetSelectable(false))

		clicks := 0
		merged := tview.NewTableCell("MERGE").SetSpan(2, 2).
			SetTextColor(tcell.ColorYellow).
			SetClickedFunc(func() bool { clicks++; return false })
		table.SetCell(1, 1, merged)
		table.SetCell(1, 2, tview.NewTableCell("COVER12"))
		table.SetCell(2, 1, tview.NewTableCell("COVER21"))
		table.SetCell(2, 2, tview.NewTableCell("COVER22"))

		var events [][2]int
		table.SetSelectionChangedFunc(func(r, col int) {
			events = append(events, [2]int{r, col})
		})

		table.Draw(screen)

		// Click a covered position deep inside the 2x2 anchor (logical (2,2),
		// screen (20,5)); every callback must use the anchor (1,1).
		check(spanClick(table, 20, 5), "mouse click consumed")
		check(clicks == 1, "anchor Clicked handler fired exactly once, got %d", clicks)
		check(len(events) == 1, "selectionChanged fired exactly once, got %d events %v", len(events), events)
		check(len(events) == 1 && events[0] == [2]int{1, 1}, "click callback coords are anchor (1,1), got %v", events)
		r, col := table.GetSelection()
		check(r == 1 && col == 1, "GetSelection normalized to anchor (1,1), got (%d,%d)", r, col)

		// Hit testing at several covered positions and at the canceled cross.
		for _, pt := range []struct{ x, y int }{
			{20, 5}, // covered (2,2)
			{26, 3}, // covered column 2 on anchor text row
			{10, 5}, // covered (2,1)
			{18, 4}, // canceled internal crossing
		} {
			hr, hc := table.CellAt(pt.x, pt.y)
			check(hr == 1 && hc == 1, "CellAt(%d,%d) -> anchor (1,1), got (%d,%d)", pt.x, pt.y, hr, hc)
		}
		lr, lc := table.CellAt(9, 3) // surviving left edge of the span
		check(lr == -1 && lc == -1, "span edge line hit returns (-1,-1), got (%d,%d)", lr, lc)

		// Selection background is painted over the whole merged rectangle
		// using Table's default swap of the anchor cell's own colors
		// (yellow text on black -> black on yellow).
		table.Draw(screen)
		check(spanRune(screen, 10, 3) == 'M', "selected anchor text still drawn, got %q", spanRune(screen, 10, 3))
		fgSel, bgSel := spanColors(screen, 10, 3)
		check(bgSel == tcell.ColorYellow && fgSel == tcell.ColorBlack,
			"selected anchor swaps cell colors to black-on-yellow, got fg=%v bg=%v", fgSel, bgSel)
		_, bgCovered := spanColors(screen, 20, 5)
		check(bgCovered == tcell.ColorYellow, "covered sub-position shares selection background, got %v", bgCovered)
		check(len(events) == 1, "redraw does not emit selectionChanged, got %d", len(events))

		// Down crosses the anchor's full two-row span to END at target col 2.
		spanSendKey(table, tcell.KeyDown, 0)
		r, col = table.GetSelection()
		check(r == 3 && col == 2, "Down crosses span to END (3,2), got (%d,%d)", r, col)
		check(len(events) == 2 && events[1] == [2]int{3, 2}, "Down callback (3,2), got %v", events)

		// Up from END at the remembered column lands on the same MERGE anchor
		// via its covered (2,2) position: no spinning on the covered cell.
		spanSendKey(table, tcell.KeyUp, 0)
		r, col = table.GetSelection()
		check(r == 1 && col == 1, "Up returns to same anchor MERGE (1,1), got (%d,%d)", r, col)
		check(len(events) == 3 && events[2] == [2]int{1, 1}, "Up callback uses anchor (1,1), got %v", events)

		// Right at the span's right edge stops at the table edge without a
		// new callback; Left leaves through the anchor's left edge to L1.
		spanSendKey(table, tcell.KeyRight, 0)
		r, col = table.GetSelection()
		check(r == 1 && col == 1, "Right at edge stays on anchor, got (%d,%d)", r, col)
		check(len(events) == 3, "edge stop emits no callback, got %d", len(events))
		spanSendKey(table, tcell.KeyLeft, 0)
		r, col = table.GetSelection()
		check(r == 1 && col == 0, "Left leaves span to L1 (1,0), got (%d,%d)", r, col)
		check(len(events) == 4 && events[3] == [2]int{1, 0}, "Left callback (1,0), got %v", events)

		// Right from L1 re-enters the same MERGE anchor.
		spanSendKey(table, tcell.KeyRight, 0)
		r, col = table.GetSelection()
		check(r == 1 && col == 1, "Right from L1 selects MERGE anchor again, got (%d,%d)", r, col)
		check(len(events) == 5 && events[4] == [2]int{1, 1}, "re-entry callback (1,1), got %v", events)

		// Click END, then Left: the NotSelectable LOCKED anchor at (3,1) is
		// skipped as a whole and selection lands on L3 (3,0).
		check(spanClick(table, 20, 7), "click END consumed")
		r, col = table.GetSelection()
		check(r == 3 && col == 2, "click END selects (3,2), got (%d,%d)", r, col)
		spanSendKey(table, tcell.KeyLeft, 0)
		r, col = table.GetSelection()
		check(r == 3 && col == 0, "Left skips whole NotSelectable LOCKED to L3 (3,0), got (%d,%d)", r, col)
		for _, ev := range events {
			check(ev != [2]int{3, 1}, "NotSelectable (3,1) never became selection, events=%v", events)
		}
		// Right from L3 skips LOCKED again and reaches END.
		spanSendKey(table, tcell.KeyRight, 0)
		r, col = table.GetSelection()
		check(r == 3 && col == 2, "Right from L3 skips LOCKED to END (3,2), got (%d,%d)", r, col)

		// The keyboard-selected anchor is painted through the same layout.
		table.Draw(screen)
		check(spanRune(screen, 19, 7) == 'E', "keyboard-selected END text drawn, got %q", spanRune(screen, 19, 7))
		_, endBg := spanColors(screen, 19, 7)
		check(endBg == tcell.ColorWhite, "keyboard-selected END has selection background, got %v", endBg)

		// Public Select() on a logical position covered by the 2x2 span is
		// normalized to the anchor and the callback receives anchor coords.
		beforeEvents := len(events)
		table.Select(2, 2) // logical covered cell inside MERGE (anchor 1,1)
		r, col = table.GetSelection()
		check(r == 1 && col == 1, "Select(2,2) normalizes covered position to anchor (1,1), got (%d,%d)", r, col)
		check(len(events) == beforeEvents+1 && events[len(events)-1] == [2]int{1, 1},
			"Select normalization emits one anchor callback, tail=%v", events[len(events)-1])
	})
}

// --- TestSpanProjection -----------------------------------------------------

// TestSpanProjection covers logical-first projection: an anchor whose top is
// scrolled away still shows a fragment taken from its original wrapped line
// position; a span crossing the frozen row/column cross has its interior
// lines removed and hits resolve to the anchor; and narrowing the window
// only clips while fixed column widths and wrapping positions stay unchanged.
func TestSpanProjection(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		check := c.Check

		// 1) Anchor off-screen, later wrapped fragment still visible.
		{
			screen := spanTestScreen(t, 50, 12)
			table := tview.NewTable()
			table.SetSpanColumns([]int{8, 20})
			table.SetRect(0, 0, 50, 12)

			const width = 29 // 8 + 20 + one internal column gap
			long := ""
			for i := 0; i < 24; i++ {
				long += "0123456789"
			}
			lines := tview.WordWrap(long, width)
			check(len(lines) >= 8, "fixture produces many wrapped lines, got %d", len(lines))

			anchor := tview.NewTableCell(long).SetSpan(4, 2)
			table.SetCell(0, 0, anchor)
			for r := 1; r < 4; r++ {
				table.SetCellSimple(r, 0, fmt.Sprintf("x%d0", r))
				table.SetCellSimple(r, 1, fmt.Sprintf("x%d1", r))
			}
			for r := 4; r < 8; r++ {
				table.SetCellSimple(r, 0, fmt.Sprintf("r%d", r))
				table.SetCellSimple(r, 1, fmt.Sprintf("v%d", r))
			}
			// Offset by two logical rows: the anchor's first wrapped lines
			// lie in the skipped prefix; a later line is projected to y=0.
			table.SetOffset(2, 0)
			table.Draw(screen)

			wantFragment := lines[3]
			gotRow := spanRowString(screen, 1, 0, width)
			check(gotRow == wantFragment,
				"visible fragment is original wrapped line 3 %q, got %q", wantFragment, gotRow)
			check(spanRune(screen, 1, 0) == rune(wantFragment[0]),
				"fragment starts at original line char %q, got %q", wantFragment[0], spanRune(screen, 1, 0))
			check(spanRune(screen, 1, 0) != rune(lines[0][0]),
				"fragment must not restart at the first wrapped line, got %q", spanRune(screen, 1, 0))
			// The visible fragment is still hit-tested to the off-top anchor.
			hr, hc := table.CellAt(1, 0)
			check(hr == 0 && hc == 0, "visible fragment hit resolves to anchor (0,0), got (%d,%d)", hr, hc)
			// The outer vertical frame of the projected rows still draws.
			check(spanRune(screen, 0, 0) == tview.Borders.Vertical, "projected outer left frame, got %q", spanRune(screen, 0, 0))
		}

		// 2) A span crossing the frozen row/column cross (SetFixed(1,1)).
		{
			screen := spanTestScreen(t, 40, 16)
			table := tview.NewTable()
			table.SetSpanColumns([]int{6, 6, 10})
			table.SetRect(0, 0, 40, 16)
			table.SetFixed(1, 1)

			cross := tview.NewTableCell("CROSSSPAN-TEXT").SetSpan(2, 2)
			table.SetCell(0, 0, cross)
			table.SetCell(0, 2, tview.NewTableCell("H2"))
			table.SetCellSimple(1, 2, "r1c2")
			table.SetCellSimple(2, 0, "r2name")
			table.SetCellSimple(2, 1, "r2c1")
			table.SetCellSimple(2, 2, "r2c2")
			table.Draw(screen)

			// The frozen cross at logical (7,2) is inside the span and its
			// crossing lines are canceled: no cross rune remains there.
			check(spanRune(screen, 7, 2) == ' ', "frozen cross inside span is released blank, got %q", spanRune(screen, 7, 2))
			// Text uses the released frozen-column separator cell (x=7 on
			// the anchor's first text row y=1 holds 'P' of CROSSSPAN-TEX).
			check(spanRune(screen, 7, 1) == 'P', "span text crosses frozen column seam, got %q", spanRune(screen, 7, 1))
			// At the top seam the vertical arm into the span is gone, leaving
			// only the horizontal top segment.
			check(spanRune(screen, 7, 0) == tview.Borders.Horizontal, "seam top junction loses removed vertical arm, got %q", spanRune(screen, 7, 0))
			check(spanRune(screen, 0, 0) == tview.Borders.TopLeft, "outer corner still drawn, got %q", spanRune(screen, 0, 0))
			// Hit testing on both sides of the freeze seams returns the anchor.
			for _, pt := range []struct{ x, y int }{
				{7, 2}, // the canceled frozen cross
				{7, 1}, // released seam column with text
				{1, 3}, // covered row 1, fixed name column side
				{13, 3},
			} {
				hr, hc := table.CellAt(pt.x, pt.y)
				check(hr == 0 && hc == 0, "cross-freeze CellAt(%d,%d) -> (0,0), got (%d,%d)", pt.x, pt.y, hr, hc)
			}
			// A real surviving line still reports (-1,-1).
			hr, hc := table.CellAt(14, 1) // boundary between col1 and col2 at header row
			check(hr == -1 && hc == -1, "surviving separator hit -> (-1,-1), got (%d,%d)", hr, hc)

			// Scrolling with the fixed region keeps the fixed fragment at
			// its original screen position while the table still draws.
			table.SetOffset(1, 1)
			table.Draw(screen)
			check(spanRune(screen, 1, 1) == 'C', "fixed fragment first char stays at (1,1) after scroll, got %q", spanRune(screen, 1, 1))
			// Coordinates strictly inside the fixed prefix keep their original
			// text position (x=6 is the 6th char of the wrapped line -> 'S').
			check(spanRune(screen, 6, 1) == 'S', "fixed prefix text unchanged after scroll, got %q", spanRune(screen, 6, 1))
			// The seam screen column is occupied by the scroll origin line.
			check(spanRune(screen, 7, 1) == tview.Borders.Vertical, "seam column shows projected scroll boundary, got %q", spanRune(screen, 7, 1))
		}

		// 3) Window narrowing changes clipping only; widths and wrapping are
		// fixed from the full logical layout.
		{
			screen := spanTestScreen(t, 60, 20)
			table := tview.NewTable()
			const wideText = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
			table.SetSpanColumns([]int{10, 10}) // merged width W = 21
			table.SetRect(0, 0, 60, 20)
			table.SetCell(0, 0, tview.NewTableCell(wideText).SetSpan(1, 2))
			table.Draw(screen)

			wantLines := tview.WordWrap(wideText, 21)
			check(len(wantLines) == 2 && wantLines[0] == "ABCDEFGHIJKLMNOPQRSTU" && wantLines[1] == "VWXYZ",
				"fixed wrapping expectation, got %v", wantLines)
			beforeFirst := spanRune(screen, 1, 1)
			check(beforeFirst == 'A', "wide: first char at (1,1), got %q", beforeFirst)
			check(spanRune(screen, 21, 1) == 'U', "wide: wrapped line 1 last char at (21,1), got %q", spanRune(screen, 21, 1))
			check(spanRune(screen, 1, 2) == 'V', "wide: second wrapped line at y=2, got %q", spanRune(screen, 1, 2))

			// Narrow the window (and the table rect) to 20 columns.
			screen.SetSize(20, 20)
			table.SetRect(0, 0, 20, 20)
			table.Draw(screen)

			check(spanRune(screen, 1, 1) == beforeFirst && spanRune(screen, 1, 1) == 'A',
				"narrow: first char keeps original position (1,1), got %q", spanRune(screen, 1, 1))
			check(spanRune(screen, 19, 1) == 'S', "narrow: visible prefix ends at S (x=19), got %q", spanRune(screen, 19, 1))
			check(spanRune(screen, 1, 2) == 'V' && spanRune(screen, 5, 2) == 'Z',
				"narrow: wrapping/line positions unchanged (VWXYZ at y=2), got %q/%q", spanRune(screen, 1, 2), spanRune(screen, 5, 2))
			ch, _, _, _ := screen.GetContent(20, 1)
			check(ch == 0 || ch == ' ', "narrow: column beyond inner width is not written by table, got %q", ch)
		}

		// 4) Content clipped at the inner frame never touches a neighboring
		// screen area (a sentinel cell outside the table rect survives).
		{
			screen := spanTestScreen(t, 40, 12)
			table := tview.NewTable()
			table.SetSpanColumns([]int{10, 10})
			table.SetRect(0, 0, 12, 12) // inner width 12 < logical width 23
			table.SetCell(0, 0, tview.NewTableCell("ABCDEFGHIJKLMNOPQRSTUVWXYZ").SetSpan(1, 2))
			screen.SetContent(15, 5, 'Z', nil, tcell.StyleDefault)
			table.Draw(screen)
			check(spanRune(screen, 1, 1) == 'A', "clipped table still draws from origin, got %q", spanRune(screen, 1, 1))
			check(spanRune(screen, 11, 1) == 'K', "clipped prefix reaches inner edge (x=11 -> K), got %q", spanRune(screen, 11, 1))
			check(spanRune(screen, 12, 1) == ' ', "cell just outside inner frame untouched, got %q", spanRune(screen, 12, 1))
			check(spanRune(screen, 15, 5) == 'Z', "neighbor sentinel outside table rect survives, got %q", spanRune(screen, 15, 5))
		}

		// 5) Keyboard selection in a tall table scrolls by the smallest logical
		// offset that brings the target anchor's text into the scroll region.
		{
			screen := spanTestScreen(t, 30, 8)
			table := tview.NewTable().SetSelectable(true, true)
			table.SetSpanColumns([]int{10, 10})
			table.SetRect(0, 0, 30, 8)
			for r := 0; r < 20; r++ {
				table.SetCellSimple(r, 0, fmt.Sprintf("R%02d", r))
				table.SetCellSimple(r, 1, fmt.Sprintf("V%02d", r))
			}
			// Sixteen Down presses walk the one-row anchors to row 16.
			for i := 0; i < 16; i++ {
				spanSendKey(table, tcell.KeyDown, 0)
			}
			r, c := table.GetSelection()
			check(r == 16 && c == 0, "keyboard walked to row 16, got (%d,%d)", r, c)
			table.Draw(screen) // Draw applies the minimal-offset clamp.
			offR, offC := table.GetOffset()
			check(offR == 13 && offC == 0, "minimal logical row offset is 13 (anchor text lands on last viewport row), got (%d,%d)", offR, offC)
			// Row 16's text "R16" starts at logical (1,33); with offset 13 its
			// line maps to screen y=7 and x=1, and is actually painted.
			check(spanRune(screen, 1, 7) == 'R', "clamped target text visible at (1,7), got %q", spanRune(screen, 1, 7))
			check(spanRowString(screen, 1, 7, 3) == "R16", "clamped target row reads R16, got %q", spanRowString(screen, 1, 7, 3))
			hr, hc := table.CellAt(1, 7)
			check(hr == 16 && hc == 0, "visible clamped target hit resolves to (16,0), got (%d,%d)", hr, hc)
			// The projected grid still draws its outer frame: the screen row
			// below the seam junction carries the left vertical rune.
			check(spanRune(screen, 0, 1) == tview.Borders.Vertical, "scrolled projection draws outer frame vertical, got %q", spanRune(screen, 0, 1))
			check(spanRune(screen, 0, 0) == tview.Borders.LeftT, "scroll-origin left junction is LeftT, got %q", spanRune(screen, 0, 0))
		}
	})
}
