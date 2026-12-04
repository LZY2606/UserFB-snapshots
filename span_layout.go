package tview

import (
	"sort"

	"github.com/gdamore/tcell/v2"
	colorful "github.com/lucasb-eyer/go-colorful"
)

// Span grid arm bits used to choose junction runes from the line segments
// that actually survive around an intersection.
const (
	spanArmUp uint8 = 1 << iota
	spanArmDown
	spanArmLeft
	spanArmRight
)

// spanAnchor is one merged cell. The cell at (ar, ac) is the anchor provided
// by the TableContent; the anchor covers sr logical rows and sc logical
// columns.
type spanAnchor struct {
	ar, ac     int // Anchor logical row and column.
	sr, sc     int // Covered logical rows and columns.
	cell       *TableCell
	lines      []string // Text wrapped once, in the full covered text width.
	lineY      []int    // Logical grid y coordinate of each wrapped line.
	lineX      []int    // Logical grid x coordinate of each wrapped line start.
	lineWidth  []int    // Visible screen width of each wrapped line.
	textWidth  int      // Width used for wrapping (covered widths + inner gaps).
	rectX0     int      // Logical grid rectangle including the outer frame.
	rectY0     int
	rectX1     int
	rectY1     int
	projectedX int // Last projected screen-relative origin of the first line.
	projectedY int
	hasProject bool
}

// spanModel is the complete logical layout of a span table, computed once per
// draw (or on demand for hit testing). Projection onto the viewport is a
// separate, pure coordinate mapping so that fixed and scrolled fragments keep
// their original logical text positions.
type spanModel struct {
	widths []int

	rows int // Number of logical rows (from TableContent).
	cols int // Number of logical columns (len of SetSpanColumns widths).

	textX  []int // Text start x of each logical column (logical grid coords).
	boundX []int // Vertical grid line x for boundaries 0..cols.
	textY  []int // Text start y of each logical row.
	boundY []int // Horizontal grid line y for boundaries 0..rows.
	rowH   []int // Height of each logical row in terminal cells (grown).

	anchors []*spanAnchor
	owner   [][]int // owner[r][c] = anchor index covering logical cell (r,c).

	// lineRune holds the rune drawn at each logical grid cell, or 0 for
	// content/background cells (including separator positions released by a
	// span's interior).
	lineRune [][]rune
	tableW   int
	tableH   int

	// Projection snapshot (relative to the inner rect origin).
	innerW, innerH int
	seamX, originX int // Fixed/scroll split and scroll origin on the x axis.
	seamY, originY int // Fixed/scroll split and scroll origin on the y axis.
}

func spanClamp(v, lo, hi int) int {
	if v < lo {
		return lo
	}
	if v > hi {
		return hi
	}
	return v
}

func spanAbs(v int) int {
	if v < 0 {
		return -v
	}
	return v
}

// spanCellSize returns the configured span of a cell, defaulting to 1×1.
func spanCellSize(cell *TableCell) (rows, columns int) {
	rows, columns = 1, 1
	if cell != nil {
		if cell.spanRows > 0 {
			rows = cell.spanRows
		}
		if cell.spanColumns > 0 {
			columns = cell.spanColumns
		}
	}
	return rows, columns
}

// buildSpanModel performs the full logical layout: anchor scan in row-major
// order, one WordWrap pass per anchor at its merged width, row-height growth,
// grid geometry and the surviving line mask. It does not touch the
// TableContent, so covered cells remain readable through GetCell.
func (t *Table) buildSpanModel() *spanModel {
	widths := append([]int(nil), t.spanWidths...)
	cols := len(widths)
	rows := t.content.GetRowCount()

	m := &spanModel{
		widths: widths,
		rows:   rows,
		cols:   cols,
		rowH:   make([]int, rows),
		owner:  make([][]int, rows),
	}
	for r := 0; r < rows; r++ {
		m.rowH[r] = 1
		m.owner[r] = make([]int, cols)
		for c := 0; c < cols; c++ {
			m.owner[r][c] = -1
		}
	}

	// Anchor scan, row-major. Positions already covered by an earlier anchor
	// do not produce another cell.
	for r := 0; r < rows; r++ {
		for c := 0; c < cols; c++ {
			if m.owner[r][c] != -1 {
				continue
			}
			cell := t.content.GetCell(r, c)
			sr, sc := spanCellSize(cell)

			// Text width: covered column text widths plus the internal
			// separator columns whose lines are removed inside the span.
			textWidth := sc - 1
			for k := 0; k < sc; k++ {
				textWidth += widths[c+k]
			}

			a := &spanAnchor{
				ar:        r,
				ac:        c,
				sr:        sr,
				sc:        sc,
				cell:      cell,
				textWidth: textWidth,
			}
			text := ""
			if cell != nil {
				text = cell.Text
			}
			a.lines = WordWrap(text, textWidth)

			// Grow the covered rows (and their internal gap rows count as
			// usable space) until the wrapped lines fit. Any shortage is
			// added to the last covered logical row, in anchor order.
			available := sr - 1
			for rr := r; rr < r+sr; rr++ {
				available += m.rowH[rr]
			}
			if needed := len(a.lines); needed > available {
				m.rowH[r+sr-1] += needed - available
			}

			ai := len(m.anchors)
			m.anchors = append(m.anchors, a)
			for rr := r; rr < r+sr; rr++ {
				for cc := c; cc < c+sc; cc++ {
					m.owner[rr][cc] = ai
				}
			}
		}
	}

	// Horizontal geometry: outer frame at boundary 0, then text bands and
	// one separator column between adjacent logical columns.
	m.boundX = make([]int, cols+1)
	m.textX = make([]int, cols)
	x := 0
	for c := 0; c < cols; c++ {
		m.boundX[c] = x
		m.textX[c] = x + 1
		x += 1 + widths[c]
	}
	m.boundX[cols] = x
	m.tableW = x + 1

	// Vertical geometry. Row heights may have grown.
	m.boundY = make([]int, rows+1)
	m.textY = make([]int, rows)
	y := 0
	for r := 0; r < rows; r++ {
		m.boundY[r] = y
		m.textY[r] = y + 1
		y += 1 + m.rowH[r]
	}
	m.boundY[rows] = y
	m.tableH = y + 1

	// Anchor rectangles and per-line logical positions.
	for _, a := range m.anchors {
		a.rectX0 = m.boundX[a.ac]
		a.rectX1 = m.boundX[a.ac+a.sc]
		a.rectY0 = m.boundY[a.ar]
		a.rectY1 = m.boundY[a.ar+a.sr]
		for i, line := range a.lines {
			a.lineY = append(a.lineY, m.textY[a.ar]+i)
			lw := TaggedStringWidth(line)
			a.lineWidth = append(a.lineWidth, lw)
			lx := m.textX[a.ac]
			if a.cell != nil {
				switch a.cell.Align {
				case AlignRight:
					if lw < a.textWidth {
						lx = m.textX[a.ac] + a.textWidth - lw
					}
				case AlignCenter:
					if lw < a.textWidth {
						lx = m.textX[a.ac] + (a.textWidth-lw)/2
					}
				}
			}
			a.lineX = append(a.lineX, lx)
		}
	}

	m.buildLineMask()
	return m
}

// buildLineMask marks the grid line cells that survive span removal and picks
// junction runes from the adjacent surviving segments.
func (m *spanModel) buildLineMask() {
	m.lineRune = make([][]rune, m.tableH)
	isLine := make([][]bool, m.tableH)
	for y := 0; y < m.tableH; y++ {
		m.lineRune[y] = make([]rune, m.tableW)
		isLine[y] = make([]bool, m.tableW)
	}

	// A horizontal segment at boundary b across column c is removed when the
	// boundary is internal to a span covering that column.
	horizontalRemoved := func(b, c int) bool {
		for _, a := range m.anchors {
			if c >= a.ac && c < a.ac+a.sc && b > a.ar && b < a.ar+a.sr {
				return true
			}
		}
		return false
	}
	for b := 0; b <= m.rows; b++ {
		y := m.boundY[b]
		for c := 0; c < m.cols; c++ {
			if horizontalRemoved(b, c) {
				continue
			}
			for x := m.textX[c]; x < m.textX[c]+m.widths[c]; x++ {
				isLine[y][x] = true
				m.lineRune[y][x] = Borders.Horizontal
			}
		}
	}

	// A vertical segment at boundary b alongside row r is removed when the
	// boundary is internal to a span covering that row.
	verticalRemoved := func(b, r int) bool {
		for _, a := range m.anchors {
			if r >= a.ar && r < a.ar+a.sr && b > a.ac && b < a.ac+a.sc {
				return true
			}
		}
		return false
	}
	for b := 0; b <= m.cols; b++ {
		x := m.boundX[b]
		for r := 0; r < m.rows; r++ {
			if verticalRemoved(b, r) {
				continue
			}
			for y := m.textY[r]; y < m.textY[r]+m.rowH[r]; y++ {
				isLine[y][x] = true
				m.lineRune[y][x] = Borders.Vertical
			}
		}
	}

	// Junctions: derive the rune from the arms that still have segments.
	for b := 0; b <= m.cols; b++ {
		x := m.boundX[b]
		for k := 0; k <= m.rows; k++ {
			y := m.boundY[k]
			var arms uint8
			if b > 0 && isLine[y][x-1] {
				arms |= spanArmLeft
			}
			if b < m.cols && isLine[y][x+1] {
				arms |= spanArmRight
			}
			if k > 0 && isLine[y-1][x] {
				arms |= spanArmUp
			}
			if k < m.rows && isLine[y+1][x] {
				arms |= spanArmDown
			}
			if arms == 0 {
				continue
			}
			m.lineRune[y][x] = spanJunctionRune(arms)
		}
	}
}

func spanJunctionRune(arms uint8) rune {
	switch arms {
	case spanArmLeft | spanArmRight:
		return Borders.Horizontal
	case spanArmUp | spanArmDown:
		return Borders.Vertical
	case spanArmDown | spanArmRight:
		return Borders.TopLeft
	case spanArmDown | spanArmLeft:
		return Borders.TopRight
	case spanArmUp | spanArmRight:
		return Borders.BottomLeft
	case spanArmUp | spanArmLeft:
		return Borders.BottomRight
	case spanArmUp | spanArmDown | spanArmRight:
		return Borders.LeftT
	case spanArmUp | spanArmDown | spanArmLeft:
		return Borders.RightT
	case spanArmDown | spanArmLeft | spanArmRight:
		return Borders.TopT
	case spanArmUp | spanArmLeft | spanArmRight:
		return Borders.BottomT
	case spanArmUp | spanArmDown | spanArmLeft | spanArmRight:
		return Borders.Cross
	}
	if arms&(spanArmLeft|spanArmRight) != 0 {
		return Borders.Horizontal
	}
	return Borders.Vertical
}

// ownerIndex returns the anchor index covering the given logical cell.
func (m *spanModel) ownerIndex(r, c int) int {
	if r < 0 || c < 0 || r >= m.rows || c >= m.cols {
		return -1
	}
	return m.owner[r][c]
}

// normalizeAnchor maps a logical position (which may be covered by a span) to
// its anchor coordinates.
func (m *spanModel) normalizeAnchor(r, c int) (int, int, bool) {
	if ai := m.ownerIndex(r, c); ai >= 0 {
		a := m.anchors[ai]
		return a.ar, a.ac, true
	}
	return r, c, false
}

func (m *spanModel) anchorSelectable(ai int) bool {
	if ai < 0 || ai >= len(m.anchors) {
		return false
	}
	cell := m.anchors[ai].cell
	return cell != nil && !cell.NotSelectable
}

// logicalColumnAtX maps a logical grid x coordinate to the logical column
// whose box contains it (used for the remembered vertical target column).
func (m *spanModel) logicalColumnAtX(lx int) int {
	for c := 0; c < m.cols; c++ {
		if lx >= m.boundX[c] && lx < m.boundX[c+1] {
			return c
		}
	}
	if m.cols > 0 {
		return m.cols - 1
	}
	return 0
}

// applyProjection snapshots the fixed/scroll mapping used by rendering and
// hit testing. Fixed counts and offsets are counted in logical rows/columns.
func (m *spanModel) applyProjection(t *Table, innerW, innerH int) {
	m.innerW, m.innerH = innerW, innerH

	fr := spanClamp(t.fixedRows, 0, m.rows)
	fc := spanClamp(t.fixedColumns, 0, m.cols)
	offR := spanClamp(t.rowOffset, 0, m.rows)
	offC := spanClamp(t.columnOffset, 0, m.cols)

	m.seamY = m.boundY[fr]
	startR := fr + offR
	if startR > m.rows {
		startR = m.rows
	}
	m.originY = m.boundY[startR]

	m.seamX = m.boundX[fc]
	startC := fc + offC
	if startC > m.cols {
		startC = m.cols
	}
	m.originX = m.boundX[startC]
}

// projectX maps a logical grid x to a screen-relative x. The fixed prefix
// uses identity coordinates; the scroll suffix is shifted to the seam.
// Coordinates in the skipped offset gap have no projection.
func (m *spanModel) projectX(v int) (int, bool) {
	if v < m.seamX {
		return v, true
	}
	if v >= m.originX {
		return v - m.originX + m.seamX, true
	}
	return 0, false
}

func (m *spanModel) projectY(v int) (int, bool) {
	if v < m.seamY {
		return v, true
	}
	if v >= m.originY {
		return v - m.originY + m.seamY, true
	}
	return 0, false
}

func (m *spanModel) inverseX(s int) int {
	if s < m.seamX {
		return s
	}
	return s - m.seamX + m.originX
}

func (m *spanModel) inverseY(s int) int {
	if s < m.seamY {
		return s
	}
	return s - m.seamY + m.originY
}

// anchorScrollVisible reports whether at least one text cell of the anchor is
// projected into the scroll region of the inner rect under the given offsets.
func (m *spanModel) anchorScrollVisible(a *spanAnchor, fixed int, off int, axis byte, viewSize int) bool {
	if axis == 'y' {
		seam := m.boundY[spanClamp(fixed, 0, m.rows)]
		start := spanClamp(fixed+off, 0, m.rows)
		origin := m.boundY[start]
		for _, ly := range a.lineY {
			if ly < seam || ly < origin {
				continue
			}
			sy := ly - origin + seam
			if sy >= seam && sy < viewSize {
				return true
			}
		}
		return false
	}

	seam := m.boundX[spanClamp(fixed, 0, m.cols)]
	start := spanClamp(fixed+off, 0, m.cols)
	origin := m.boundX[start]
	for i := range a.lines {
		for lx := a.lineX[i]; lx < a.lineX[i]+a.lineWidth[i]; lx++ {
			if lx < seam || lx < origin {
				continue
			}
			sx := lx - origin + seam
			if sx >= seam && sx < viewSize {
				return true
			}
		}
	}
	return false
}

// clampOffsets moves row/column offsets by the smallest logical amount that
// brings the selected anchor's text into the scroll region. The fixed region
// is never moved; an anchor already shown by the fixed region causes no
// scrolling.
func (m *spanModel) clampOffsets(t *Table, innerW, innerH int) {
	ai := m.ownerIndex(t.selectedRow, t.selectedColumn)
	if ai < 0 {
		return
	}
	a := m.anchors[ai]

	curR := spanClamp(t.rowOffset, 0, m.rows)
	bestR := -1
	for off := 0; off <= m.rows; off++ {
		if m.anchorScrollVisible(a, t.fixedRows, off, 'y', innerH) &&
			(bestR == -1 || spanAbs(off-curR) < spanAbs(bestR-curR)) {
			bestR = off
		}
	}
	if bestR != -1 {
		t.rowOffset = bestR
	}

	curC := spanClamp(t.columnOffset, 0, m.cols)
	bestC := -1
	for off := 0; off <= m.cols; off++ {
		if m.anchorScrollVisible(a, t.fixedColumns, off, 'x', innerW) &&
			(bestC == -1 || spanAbs(off-curC) < spanAbs(bestC-curC)) {
			bestC = off
		}
	}
	if bestC != -1 {
		t.columnOffset = bestC
	}
}

// spanRecolor recolors a rectangle of an arbitrary screen (the logical
// canvas) while preserving runes, mirroring Table.colorBackground.
func spanRecolor(screen tcell.Screen, fromX, fromY, w, h int,
	backgroundColor, textColor tcell.Color, backgroundTransparent, textTransparent bool,
	attr tcell.AttrMask, invert bool) {
	totalW, totalH := screen.Size()
	for by := 0; by < h && fromY+by < totalH; by++ {
		for bx := 0; bx < w && fromX+bx < totalW; bx++ {
			px, py := fromX+bx, fromY+by
			ch, comb, style, _ := screen.GetContent(px, py)
			fg, bg, a := style.Decompose()
			if invert {
				style = style.Background(textColor).Foreground(backgroundColor)
			} else {
				if !backgroundTransparent {
					bg = backgroundColor
				}
				if !textTransparent {
					fg = textColor
				}
				if attr != 0 {
					a = attr
				}
				style = style.Background(bg).Foreground(fg).Attributes(a)
			}
			screen.SetContent(px, py, ch, comb, style)
		}
	}
}

type spanCellInfo struct {
	x, y, w, h int
	cell       *TableCell
	selected   bool
}

// drawSpan renders the complete logical span table onto an offscreen
// SimulationScreen (wrapping and row heights are finalized there), applies
// cell backgrounds and selection, then projects the logical cells onto the
// real screen through the fixed/scroll mapping with viewport clipping.
func (t *Table) drawSpan(screen tcell.Screen) {
	defer func() { t.clampToSelection = false }()

	m := t.buildSpanModel()
	t.span = m

	ix, iy, iw, ih := t.GetInnerRect()

	// Normalize the selection to an anchor.
	if t.rowsSelectable || t.columnsSelectable {
		t.selectedRow = max(0, t.selectedRow)
		t.selectedColumn = max(0, t.selectedColumn)
		if ai := m.ownerIndex(t.selectedRow, t.selectedColumn); ai >= 0 {
			a := m.anchors[ai]
			t.selectedRow, t.selectedColumn = a.ar, a.ac
		}
	}
	if t.rowOffset < 0 {
		t.rowOffset = 0
	}
	if t.columnOffset < 0 {
		t.columnOffset = 0
	}

	if t.clampToSelection {
		m.clampOffsets(t, iw, ih)
	}
	m.applyProjection(t, iw, ih)

	// Logical canvas: full table size, independent of the terminal window.
	buf := tcell.NewSimulationScreen("")
	if err := buf.Init(); err != nil {
		// The UTF-8 simulation canvas is always available in this module;
		// keep a functional direct-render fallback just in case.
		t.drawSpanDirect(screen, m, ix, iy, iw, ih)
		return
	}
	defer buf.Fini()
	buf.SetSize(m.tableW, m.tableH)

	fillStyle := tcell.StyleDefault.Background(t.backgroundColor)
	for ly := 0; ly < m.tableH; ly++ {
		for lx := 0; lx < m.tableW; lx++ {
			buf.SetContent(lx, ly, ' ', nil, fillStyle)
		}
	}

	// Grid lines (outer frame plus surviving separators and junctions).
	borderStyle := tcell.StyleDefault.Background(t.backgroundColor).Foreground(t.bordersColor)
	for ly := 0; ly < m.tableH; ly++ {
		for lx := 0; lx < m.tableW; lx++ {
			if ch := m.lineRune[ly][lx]; ch != 0 {
				buf.SetContent(lx, ly, ch, nil, borderStyle)
			}
		}
	}

	// Anchor text. Wrapped lines are placed at their original logical y
	// positions; alignment and color tags are handled by printWithStyle.
	for _, a := range m.anchors {
		cell := a.cell
		if cell == nil {
			continue
		}
		style := cell.Style
		if style == tcell.StyleDefault {
			style = tcell.StyleDefault.Background(cell.BackgroundColor).Foreground(cell.Color).Attributes(cell.Attributes)
		}
		for i, line := range a.lines {
			printWithStyle(buf, line, m.textX[a.ac], a.lineY[i], 0, a.textWidth, cell.Align, style, cell.Transparent)
		}
	}

	// Backgrounds and selection, using the same color ordering as the
	// ordinary Table (brightest background last; selected cells last).
	selAI := -1
	if t.rowsSelectable && t.columnsSelectable {
		selAI = m.ownerIndex(t.selectedRow, t.selectedColumn)
	}
	cellsByBackground := make(map[tcell.Color][]*spanCellInfo)
	var backgroundColors []tcell.Color
	for ai, a := range m.anchors {
		cell := a.cell
		if cell == nil {
			continue
		}
		bgColor := cell.BackgroundColor
		if cell.Style != tcell.StyleDefault {
			_, bgColor, _ = cell.Style.Decompose()
		}
		selected := ai == selAI && !cell.NotSelectable
		info := &spanCellInfo{
			x:        a.rectX0,
			y:        a.rectY0,
			w:        a.rectX1 - a.rectX0 + 1,
			h:        a.rectY1 - a.rectY0 + 1,
			cell:     cell,
			selected: selected,
		}
		entries := cellsByBackground[bgColor]
		cellsByBackground[bgColor] = append(entries, info)
		if len(entries) == 0 {
			backgroundColors = append(backgroundColors, bgColor)
		}
	}
	sort.Slice(backgroundColors, func(i, j int) bool {
		r, g, b := backgroundColors[i].RGB()
		c := colorful.Color{R: float64(r) / 255, G: float64(g) / 255, B: float64(b) / 255}
		_, _, li := c.Hcl()
		r, g, b = backgroundColors[j].RGB()
		c = colorful.Color{R: float64(r) / 255, G: float64(g) / 255, B: float64(b) / 255}
		_, _, lj := c.Hcl()
		return li < lj
	})

	var selectedInfos []*spanCellInfo
	for _, bgColor := range backgroundColors {
		for _, info := range cellsByBackground[bgColor] {
			cell := info.cell
			textColor := cell.Color
			if cell.Style != tcell.StyleDefault {
				textColor, _, _ = cell.Style.Decompose()
			}
			if info.selected {
				selectedInfos = append(selectedInfos, info)
				continue
			}
			spanRecolor(buf, info.x, info.y, info.w, info.h, bgColor, textColor, cell.Transparent, true, 0, false)
		}
	}
	for _, info := range selectedInfos {
		cell := info.cell
		bgColor := cell.BackgroundColor
		textColor := cell.Color
		if cell.Style != tcell.StyleDefault {
			textColor, bgColor, _ = cell.Style.Decompose()
		}
		switch {
		case cell.SelectedStyle != tcell.StyleDefault:
			selFg, selBg, selAttr := cell.SelectedStyle.Decompose()
			spanRecolor(buf, info.x, info.y, info.w, info.h, selBg, selFg, false, false, selAttr, false)
		case t.selectedStyle != tcell.StyleDefault:
			selFg, selBg, selAttr := t.selectedStyle.Decompose()
			spanRecolor(buf, info.x, info.y, info.w, info.h, selBg, selFg, false, false, selAttr, false)
		default:
			spanRecolor(buf, info.x, info.y, info.w, info.h, bgColor, textColor, false, false, 0, true)
		}
	}

	// Project the logical canvas onto the inner rect, clipping to it. Every
	// screen cell is a copy of its original logical cell; fragments of a
	// span therefore keep their original text positions.
	for ly := 0; ly < m.tableH; ly++ {
		sy, okY := m.projectY(ly)
		if !okY || sy < 0 || sy >= ih {
			continue
		}
		for lx := 0; lx < m.tableW; lx++ {
			sx, okX := m.projectX(lx)
			if !okX || sx < 0 || sx >= iw {
				continue
			}
			ch, comb, style, _ := buf.GetContent(lx, ly)
			screen.SetContent(ix+sx, iy+sy, ch, comb, style)
		}
	}

	// Remember anchor text positions for GetLastPosition users.
	for _, a := range m.anchors {
		if a.cell == nil || len(a.lineY) == 0 {
			continue
		}
		sx, okX := m.projectX(m.textX[a.ac])
		sy, okY := m.projectY(a.lineY[0])
		if okX && okY {
			a.projectedX, a.projectedY = sx, sy
			a.hasProject = true
			a.cell.x = ix + sx
			a.cell.y = iy + sy
			a.cell.width = a.textWidth
		}
	}
}

// drawSpanDirect is a minimal direct-projection fallback used only if the
// offscreen simulation canvas cannot be initialized.
func (t *Table) drawSpanDirect(screen tcell.Screen, m *spanModel, ix, iy, iw, ih int) {
	borderStyle := tcell.StyleDefault.Background(t.backgroundColor).Foreground(t.bordersColor)
	putLine := func(lx, ly int, ch rune) {
		sx, okX := m.projectX(lx)
		sy, okY := m.projectY(ly)
		if !okX || !okY || sx < 0 || sy < 0 || sx >= iw || sy >= ih {
			return
		}
		screen.SetContent(ix+sx, iy+sy, ch, nil, borderStyle)
	}
	for ly := 0; ly < m.tableH; ly++ {
		for lx := 0; lx < m.tableW; lx++ {
			if ch := m.lineRune[ly][lx]; ch != 0 {
				putLine(lx, ly, ch)
			}
		}
	}
	for _, a := range m.anchors {
		if a.cell == nil {
			continue
		}
		style := a.cell.Style
		if style == tcell.StyleDefault {
			style = tcell.StyleDefault.Background(a.cell.BackgroundColor).Foreground(a.cell.Color).Attributes(a.cell.Attributes)
		}
		for i, line := range a.lines {
			sy, okY := m.projectY(a.lineY[i])
			if !okY || sy < 0 || sy >= ih {
				continue
			}
			sx, okX := m.projectX(a.lineX[i])
			if !okX || sx < 0 || sx >= iw {
				continue
			}
			maxWidth := a.textWidth
			if sx+maxWidth > iw {
				maxWidth = iw - sx
			}
			printWithStyle(screen, line, ix+sx, iy+sy, 0, maxWidth, a.cell.Align, style, a.cell.Transparent)
		}
	}
}

// spanHitAt resolves absolute screen coordinates to the anchor at that
// position. Grid lines and surviving separators return (-1,-1); released
// interior positions, blank cells and text cells return their anchor. The
// third return value is the raw logical column under the pointer (used for
// the vertical target column memory).
func (t *Table) spanHitAt(x, y int) (anchorRow, anchorColumn, rawColumn int) {
	m := t.span
	if m == nil {
		m = t.buildSpanModel()
		_, _, iw, ih := t.GetInnerRect()
		m.applyProjection(t, iw, ih)
		t.span = m
	}
	ix, iy, _, _ := t.GetInnerRect()
	sx, sy := x-ix, y-iy
	lx := m.inverseX(sx)
	ly := m.inverseY(sy)
	if lx < 0 || ly < 0 || lx >= m.tableW || ly >= m.tableH {
		return -1, -1, -1
	}
	if m.lineRune[ly][lx] != 0 {
		return -1, -1, -1
	}
	for _, a := range m.anchors {
		if lx >= a.rectX0 && lx <= a.rectX1 && ly >= a.rectY0 && ly <= a.rectY1 {
			return a.ar, a.ac, m.logicalColumnAtX(lx)
		}
	}
	return -1, -1, -1
}

// handleSpanMouseClick runs the Table's mouse click semantics for a span
// hit: the anchor cell's Clicked handler fires once and Select normalizes
// covered positions to the anchor.
func (t *Table) handleSpanMouseClick(x, y int) {
	ar, ac, rawCol := t.spanHitAt(x, y)
	if ar < 0 || ac < 0 {
		return
	}
	t.spanTargetColumn = rawCol
	cell := t.content.GetCell(ar, ac)
	selectEvent := true
	if cell != nil && cell.Clicked != nil {
		if noSelect := cell.Clicked(); noSelect {
			selectEvent = false
		}
	}
	if selectEvent && (t.rowsSelectable || t.columnsSelectable) {
		t.Select(ar, ac)
	}
}

// stepSpanHorizontal moves to the next selectable anchor across the current
// anchor's left/right edge. Non-selectable anchors are skipped as whole
// spans; the edge stops the movement.
func (m *spanModel) stepSpanHorizontal(curAI int, dir int, targetColumn *int) int {
	cur := m.anchors[curAI]
	if dir > 0 {
		start := cur.ac + cur.sc
		if start >= m.cols {
			return curAI
		}
		for c := start; c < m.cols; c++ {
			ai := m.owner[cur.ar][c]
			if ai < 0 || ai == curAI {
				continue
			}
			if m.anchorSelectable(ai) {
				*targetColumn = c
				return ai
			}
		}
		return curAI
	}

	start := cur.ac - 1
	if start < 0 {
		return curAI
	}
	for c := start; c >= 0; c-- {
		ai := m.owner[cur.ar][c]
		if ai < 0 || ai == curAI {
			continue
		}
		if m.anchorSelectable(ai) {
			*targetColumn = c
			return ai
		}
	}
	return curAI
}

// stepSpanVertical moves past the current anchor's full covered row range at
// the remembered logical target column, skipping non-selectable anchors.
func (m *spanModel) stepSpanVertical(curAI int, dir int, targetColumn int) int {
	cur := m.anchors[curAI]
	tc := spanClamp(targetColumn, 0, m.cols-1)
	if dir > 0 {
		start := cur.ar + cur.sr
		if start >= m.rows {
			return curAI
		}
		for r := start; r < m.rows; r++ {
			ai := m.owner[r][tc]
			if ai < 0 || ai == curAI {
				continue
			}
			if m.anchorSelectable(ai) {
				return ai
			}
		}
		return curAI
	}

	start := cur.ar - 1
	if start < 0 {
		return curAI
	}
	for r := start; r >= 0; r-- {
		ai := m.owner[r][tc]
		if ai < 0 || ai == curAI {
			continue
		}
		if m.anchorSelectable(ai) {
			return ai
		}
	}
	return curAI
}

func (m *spanModel) firstSelectableAnchor() int {
	for ai := range m.anchors {
		if m.anchorSelectable(ai) {
			return ai
		}
	}
	return -1
}

func (m *spanModel) lastSelectableAnchor() int {
	for ai := len(m.anchors) - 1; ai >= 0; ai-- {
		if m.anchorSelectable(ai) {
			return ai
		}
	}
	return -1
}

// handleSpanKey implements anchor-based keyboard navigation for span mode.
// Left/right leave through the current span's side edges; up/down cross the
// full covered row range while keeping the logical target column determined
// by the last horizontal move or click.
func (t *Table) handleSpanKey(event *tcell.EventKey) {
	m := t.span
	if m == nil {
		m = t.buildSpanModel()
		t.span = m
	}
	if m.rows == 0 || m.cols == 0 {
		return
	}
	key := event.Key()

	// Without cell selection, arrow keys scroll the offsets as usual.
	if !t.rowsSelectable || !t.columnsSelectable {
		switch key {
		case tcell.KeyUp:
			t.trackEnd = false
			t.rowOffset--
		case tcell.KeyDown:
			t.rowOffset++
		case tcell.KeyLeft:
			t.columnOffset--
		case tcell.KeyRight:
			t.columnOffset++
		case tcell.KeyPgDn, tcell.KeyCtrlF:
			amount := t.visibleRows - t.fixedRows
			if amount < 1 {
				amount = 1
			}
			t.rowOffset += amount
		case tcell.KeyPgUp, tcell.KeyCtrlB:
			amount := t.visibleRows - t.fixedRows
			if amount < 1 {
				amount = 1
			}
			t.trackEnd = false
			t.rowOffset -= amount
		}
		return
	}

	curAI := m.ownerIndex(t.selectedRow, t.selectedColumn)
	if curAI < 0 || !m.anchorSelectable(curAI) {
		if first := m.firstSelectableAnchor(); first >= 0 {
			curAI = first
			a := m.anchors[curAI]
			t.selectedRow, t.selectedColumn = a.ar, a.ac
		} else {
			return
		}
	}

	targetCol := t.spanTargetColumn
	if targetCol < 0 || targetCol >= m.cols {
		targetCol = m.anchors[curAI].ac
	}

	newAI := curAI
	switch key {
	case tcell.KeyRight:
		newAI = m.stepSpanHorizontal(curAI, +1, &targetCol)
		t.spanTargetColumn = targetCol
	case tcell.KeyLeft:
		newAI = m.stepSpanHorizontal(curAI, -1, &targetCol)
		t.spanTargetColumn = targetCol
	case tcell.KeyDown:
		newAI = m.stepSpanVertical(curAI, +1, targetCol)
	case tcell.KeyUp:
		newAI = m.stepSpanVertical(curAI, -1, targetCol)
	case tcell.KeyHome:
		if ai := m.firstSelectableAnchor(); ai >= 0 {
			newAI = ai
		}
	case tcell.KeyEnd:
		if ai := m.lastSelectableAnchor(); ai >= 0 {
			newAI = ai
		}
	case tcell.KeyRune:
		switch event.Rune() {
		case 'l':
			newAI = m.stepSpanHorizontal(curAI, +1, &targetCol)
			t.spanTargetColumn = targetCol
		case 'h':
			newAI = m.stepSpanHorizontal(curAI, -1, &targetCol)
			t.spanTargetColumn = targetCol
		case 'j':
			newAI = m.stepSpanVertical(curAI, +1, targetCol)
		case 'k':
			newAI = m.stepSpanVertical(curAI, -1, targetCol)
		case 'g':
			if ai := m.firstSelectableAnchor(); ai >= 0 {
				newAI = ai
			}
		case 'G':
			if ai := m.lastSelectableAnchor(); ai >= 0 {
				newAI = ai
			}
		}
	case tcell.KeyEnter:
		if t.selected != nil {
			t.selected(t.selectedRow, t.selectedColumn)
		}
		return
	}

	if newAI != curAI && newAI >= 0 {
		a := m.anchors[newAI]
		t.selectedRow, t.selectedColumn = a.ar, a.ac
		t.clampToSelection = true
		if t.selectionChanged != nil {
			t.selectionChanged(a.ar, a.ac)
		}
	}
}
