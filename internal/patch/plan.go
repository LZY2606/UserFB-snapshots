package patch

import "sort"

// LineView is a line exposed to the browser/CLI with its 1-based number
// and the actual terminator found on disk.
type LineView struct {
	N        int    `json:"n"`
	Text     string `json:"text"`
	EOL      string `json:"eol"`
	EOLLabel string `json:"eolLabel"`
}

// HunkPlan is the analysis result for one patch block.
type HunkPlan struct {
	Index         int         `json:"index"`
	BaseInterval  [2]int      `json:"baseInterval"`
	Old           []string    `json:"old"`
	New           []string    `json:"new"`
	Status        string      `json:"status"` // resolved | ambiguous | unmatched | error
	Message       string      `json:"message,omitempty"`
	Candidates    []Candidate `json:"candidates,omitempty"`
	Target        *Candidate  `json:"target,omitempty"`
	Chosen        bool        `json:"chosen,omitempty"`
	Alignment     []Pair      `json:"alignment,omitempty"`
	FinalInterval *Candidate  `json:"finalInterval,omitempty"`
}

// Overlap describes two hunks whose initial-work intervals share a line.
type Overlap struct {
	Hunks     [2]int    `json:"hunks"`
	Intervals [2][2]int `json:"intervals"` // [hunkA][start,end], [hunkB][start,end]
}

// PreviewLine is one line of the projected result. Role is "keep" for
// untouched lines or "new" for lines produced by a hunk replacement.
type PreviewLine struct {
	N    int    `json:"n"`
	Text string `json:"text"`
	EOL  string `json:"eol"`
	Role string `json:"role"`
	Hunk int    `json:"hunk"`
}

// Plan is the full review result for one session.
type Plan struct {
	OK             bool          `json:"ok"`
	BaseSHA256     string        `json:"baseSha256"`
	WorkSHA256     string        `json:"workSha256"`
	Base           []LineView    `json:"base"`
	Work           []LineView    `json:"work"`
	Patch          *PatchFile    `json:"patch"`
	HunkPlans      []HunkPlan    `json:"hunkPlans"`
	Overlaps       []Overlap     `json:"overlaps"`
	Resolvable     bool          `json:"resolvable"`
	Preview        []PreviewLine `json:"preview,omitempty"`
	FinalIntervals []Candidate   `json:"finalIntervals,omitempty"`
}

// ChoiceMap maps a hunk index to the user-selected candidate START line
// (1-based, in the initial work copy).
type ChoiceMap map[int]int

// BuildPlan runs the complete analysis on in-memory file bytes. Choices
// may be nil; ambiguous hunks then stay ambiguous and the plan is not
// resolvable.
func BuildPlan(baseBytes, workBytes []byte, pf *PatchFile, choices ChoiceMap) *Plan {
	baseLines := SplitLines(baseBytes)
	workLines := SplitLines(workBytes)
	baseTexts := lineTexts(baseLines)
	workTexts := lineTexts(workLines)
	pref, suff, lcsLen := lcsTables(baseTexts, workTexts)

	p := &Plan{
		OK:         true,
		BaseSHA256: SHA256Hex(baseBytes),
		WorkSHA256: SHA256Hex(workBytes),
		Base:       ToViews(baseLines),
		Work:       ToViews(workLines),
		Patch:      pf,
		HunkPlans:  make([]HunkPlan, 0, len(pf.Hunks)),
		Overlaps:   []Overlap{},
	}

	for i, h := range pf.Hunks {
		hp := HunkPlan{
			Index:        i,
			BaseInterval: [2]int{h.BaseStart, h.BaseEnd},
			Old:          h.Old,
			New:          h.New,
		}
		if h.BaseEnd > len(baseLines) || h.BaseStart < 1 {
			hp.Status = "error"
			hp.Message = "基线区间超出基线文件行数（共 " + itoa(len(baseLines)) + " 行）"
			p.HunkPlans = append(p.HunkPlans, hp)
			continue
		}
		a := h.BaseStart - 1
		var firstDiff string
		for k := 0; k < len(h.Old); k++ {
			if baseLines[a+k].Text != h.Old[k] {
				firstDiff = "基线第 " + itoa(a+k+1) + " 行内容与补丁旧行不一致：基线为 " +
					quote(baseLines[a+k].Text) + "，补丁为 " + quote(h.Old[k])
				break
			}
		}
		if firstDiff != "" {
			hp.Status = "error"
			hp.Message = firstDiff
			p.HunkPlans = append(p.HunkPlans, hp)
			continue
		}

		cands := blockCandidates(h.Old, h.BaseStart, h.BaseEnd, baseTexts, workTexts, pref, suff, lcsLen)
		hp.Candidates = cands
		switch {
		case len(cands) == 0:
			hp.Status = "unmatched"
			hp.Message = "没有找到与基线 LCS 映射相容的旧行块位置（工作副本可能已被改动）"
		case len(cands) == 1:
			c := cands[0]
			hp.Target = &c
			hp.Status = "resolved"
			hp.Alignment = alignmentForCandidate(h, c, baseTexts, workTexts, pref, suff)
		default:
			if start, ok := choices[i]; ok {
				for _, c := range cands {
					if c.Start == start {
						cc := c
						hp.Target = &cc
						hp.Chosen = true
						hp.Status = "resolved"
						hp.Alignment = alignmentForCandidate(h, c, baseTexts, workTexts, pref, suff)
						break
					}
				}
				if hp.Target == nil {
					hp.Status = "ambiguous"
					hp.Message = "选择的位置（工作副本第 " + itoa(start) + " 行）不在候选列表中"
				}
			}
			if hp.Status != "resolved" {
				hp.Status = "ambiguous"
				hp.Message = "存在 " + itoa(len(cands)) + " 个都符合最优 LCS 映射的位置，必须由用户选择，不能静默取第一个"
			}
		}
		p.HunkPlans = append(p.HunkPlans, hp)
	}

	// Batch overlap is computed on the SAME initial work-copy coordinates
	// for every hunk (no sequential shifting).
	for i := 0; i < len(p.HunkPlans); i++ {
		ti := p.HunkPlans[i].Target
		if ti == nil {
			continue
		}
		for j := i + 1; j < len(p.HunkPlans); j++ {
			tj := p.HunkPlans[j].Target
			if tj == nil {
				continue
			}
			if intervalsOverlap(*ti, *tj) {
				p.Overlaps = append(p.Overlaps, Overlap{
					Hunks:     [2]int{i, j},
					Intervals: [2][2]int{{ti.Start, ti.End}, {tj.Start, tj.End}},
				})
			}
		}
	}

	p.Resolvable = len(p.Overlaps) == 0
	for _, hp := range p.HunkPlans {
		if hp.Status != "resolved" {
			p.Resolvable = false
		}
	}

	if p.Resolvable {
		p.Preview, p.FinalIntervals = RenderPreview(workLines, p.HunkPlans)
		for i := range p.HunkPlans {
			fi := p.FinalIntervals[i]
			p.HunkPlans[i].FinalInterval = &fi
		}
	}
	return p
}

func intervalsOverlap(a, b Candidate) bool {
	return a.Start <= b.End && b.Start <= a.End
}

// RenderPreview splices all resolved hunks into the initial work lines.
// It returns the marked preview lines and each hunk's final interval in
// the resulting file's 1-based coordinates.
func RenderPreview(work []Line, hps []HunkPlan) ([]PreviewLine, []Candidate) {
	type edit struct {
		hunk       int
		start0     int // 0-based inclusive start in work
		end0       int // 0-based exclusive end
		newLines   []string
		oldEOLs    []string
		oldSpanLen int
	}
	edits := make([]edit, 0, len(hps))
	for _, hp := range hps {
		if hp.Target == nil {
			continue
		}
		t := hp.Target
		e := edit{
			hunk:       hp.Index,
			start0:     t.Start - 1,
			end0:       t.End,
			newLines:   hp.New,
			oldSpanLen: t.End - t.Start + 1,
		}
		for k := t.Start - 1; k < t.End && k < len(work); k++ {
			e.oldEOLs = append(e.oldEOLs, work[k].EOL)
		}
		edits = append(edits, e)
	}
	sort.Slice(edits, func(i, j int) bool { return edits[i].start0 < edits[j].start0 })

	// Final intervals in ascending initial order with cumulative delta.
	final := make([]Candidate, len(hps))
	delta := 0
	for _, e := range edits {
		oldLen := e.end0 - e.start0
		newLen := len(e.newLines)
		fs := e.start0 + 1 + delta
		fe := fs + newLen - 1
		final[e.hunk] = Candidate{Start: fs, End: fe}
		delta += newLen - oldLen
	}

	preview := make([]PreviewLine, 0, len(work)+delta)
	outN := 0
	ei := 0
	for k := 0; k < len(work); {
		if ei < len(edits) && k == edits[ei].start0 {
			e := edits[ei]
			for ni, text := range e.newLines {
				eol := ""
				if len(e.oldEOLs) > 0 {
					idx := ni
					if idx >= len(e.oldEOLs) {
						idx = len(e.oldEOLs) - 1
					}
					eol = e.oldEOLs[idx]
				}
				outN++
				preview = append(preview, PreviewLine{
					N: outN, Text: text, EOL: eol, Role: "new", Hunk: e.hunk,
				})
			}
			k = e.end0
			ei++
			continue
		}
		outN++
		preview = append(preview, PreviewLine{
			N: outN, Text: work[k].Text, EOL: work[k].EOL, Role: "keep", Hunk: -1,
		})
		k++
	}
	return preview, final
}

// RenderResultBytes builds the exact output bytes for a resolvable plan.
// Untouched physical lines are copied verbatim (same Text+EOL); new
// lines inherit the replaced span's EOL position-wise, with extra new
// lines taking the last old line's terminator so the file's final
// newline status is preserved.
func RenderResultBytes(workBytes []byte, hps []HunkPlan) []byte {
	work := SplitLines(workBytes)
	preview, _ := RenderPreview(work, hps)
	lines := make([]Line, len(preview))
	for i, pl := range preview {
		lines[i] = Line{Text: pl.Text, EOL: pl.EOL}
	}
	return JoinLines(lines)
}

func lineTexts(lines []Line) []string {
	out := make([]string, len(lines))
	for i, l := range lines {
		out[i] = l.Text
	}
	return out
}

// ToViews converts physical lines to JSON-friendly views with 1-based numbers.
func ToViews(lines []Line) []LineView {
	out := make([]LineView, len(lines))
	for i, l := range lines {
		out[i] = LineView{N: i + 1, Text: l.Text, EOL: l.EOL, EOLLabel: EOLLabel(l.EOL)}
	}
	return out
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	neg := n < 0
	if neg {
		n = -n
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	if neg {
		i--
		buf[i] = '-'
	}
	return string(buf[i:])
}

func quote(s string) string {
	if len(s) > 40 {
		return "“" + s[:40] + "…”"
	}
	return "“" + s + "”"
}
