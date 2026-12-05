package patch

import (
	"bytes"
	"encoding/json"
	"fmt"
	"strconv"
	"strings"
)

// PatchFile is a simplified line patch. Each hunk carries a 1-based
// inclusive baseline interval plus the old and new line contents
// (line endings are never part of the content).
type PatchFile struct {
	Format string `json:"format,omitempty"`
	Hunks  []Hunk `json:"hunks"`
}

// Hunk is one patch block. BaseStart/BaseEnd are 1-based inclusive line
// numbers in the baseline file. Old are the lines the block replaces
// (and must equal the baseline interval contents); New are the
// replacement lines.
type Hunk struct {
	BaseStart int      `json:"baseStart"`
	BaseEnd   int      `json:"baseEnd"`
	Old       []string `json:"old"`
	New       []string `json:"new"`
}

// ParsePatch parses the simplified line-patch format.
//
// JSON form (the materials' shape):
//
//	{"format":"line-patch/1","hunks":[
//	  [2, "x", "y"],
//	  [[5, 7], ["old a", "old b"], ["new a"]]
//	]}
//
// A hunk tuple is [interval, old, new]: interval is either a single
// baseline start line or a [start, end] pair. old/new are strings (a
// "\n" inside denotes several lines) or arrays of strings. Object
// hunks with baseStart/baseEnd (or base:[s,e]) and old/new are also
// accepted.
//
// Plain-text form:
//
//	@@ 2 @@
//	-x
//	+y
//
//	@@ 5-7 @@
//	-old a
//	-old b
//	+new a
func ParsePatch(data []byte) (*PatchFile, error) {
	data = bytes.TrimPrefix(data, []byte{0xEF, 0xBB, 0xBF})
	trimmed := bytes.TrimLeft(data, " \t\r\n")
	if len(trimmed) > 0 && (trimmed[0] == '{' || trimmed[0] == '[') {
		return parseJSONPatch(data)
	}
	return parseTextPatch(data)
}

func parseJSONPatch(data []byte) (*PatchFile, error) {
	var top any
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.UseNumber()
	if err := dec.Decode(&top); err != nil {
		return nil, fmt.Errorf("patch JSON 解析失败: %w", err)
	}
	pf := &PatchFile{Format: "line-patch/1"}
	switch v := top.(type) {
	case map[string]any:
		if raw, ok := v["hunks"]; ok {
			hs, err := decodeHunkList(raw)
			if err != nil {
				return nil, err
			}
			pf.Hunks = hs
		} else if _, ok := v["baseStart"]; ok || v["base"] != nil {
			h, err := decodeHunk(top)
			if err != nil {
				return nil, err
			}
			pf.Hunks = []Hunk{h}
		} else {
			return nil, fmt.Errorf("patch JSON 缺少 hunks 字段")
		}
	case []any:
		hs, err := decodeHunkList(top)
		if err != nil {
			return nil, err
		}
		pf.Hunks = hs
	default:
		return nil, fmt.Errorf("patch JSON 顶层必须是对象或数组")
	}
	if len(pf.Hunks) == 0 {
		return nil, fmt.Errorf("patch 中没有任何补丁块")
	}
	for i := range pf.Hunks {
		if err := validateHunk(&pf.Hunks[i]); err != nil {
			return nil, fmt.Errorf("补丁块 #%d: %w", i+1, err)
		}
	}
	return pf, nil
}

func decodeHunkList(raw any) ([]Hunk, error) {
	arr, ok := raw.([]any)
	if !ok {
		return nil, fmt.Errorf("hunks 必须是数组")
	}
	hs := make([]Hunk, 0, len(arr))
	for i, item := range arr {
		h, err := decodeHunk(item)
		if err != nil {
			return nil, fmt.Errorf("补丁块 #%d: %w", i+1, err)
		}
		hs = append(hs, h)
	}
	return hs, nil
}

func decodeHunk(raw any) (Hunk, error) {
	var h Hunk
	switch v := raw.(type) {
	case []any:
		if len(v) != 3 {
			return h, fmt.Errorf("元组形式必须是 [区间, 旧行, 新行] 三项，得到 %d 项", len(v))
		}
		start, end, err := decodeInterval(v[0])
		if err != nil {
			return h, err
		}
		old, err := decodeLines(v[1])
		if err != nil {
			return h, fmt.Errorf("旧行: %w", err)
		}
		nw, err := decodeLines(v[2])
		if err != nil {
			return h, fmt.Errorf("新行: %w", err)
		}
		h.BaseStart, h.BaseEnd = start, end
		h.Old, h.New = old, nw
		if h.BaseEnd == 0 {
			h.BaseEnd = h.BaseStart + len(h.Old) - 1
		}
	case map[string]any:
		if b, ok := v["base"]; ok {
			start, end, err := decodeInterval(b)
			if err != nil {
				return h, fmt.Errorf("base 区间: %w", err)
			}
			h.BaseStart, h.BaseEnd = start, end
		}
		if bs, ok := numberField(v, "baseStart"); ok {
			h.BaseStart = bs
		}
		if be, ok := numberField(v, "baseEnd"); ok {
			h.BaseEnd = be
		}
		var err error
		if h.Old, err = decodeLines(fieldAny(v, "old", "oldLines", "old_lines")); err != nil {
			return h, fmt.Errorf("旧行: %w", err)
		}
		if h.New, err = decodeLines(fieldAny(v, "new", "newLines", "new_lines")); err != nil {
			return h, fmt.Errorf("新行: %w", err)
		}
		if h.BaseEnd == 0 && h.BaseStart != 0 {
			h.BaseEnd = h.BaseStart + len(h.Old) - 1
		}
	default:
		return h, fmt.Errorf("无法识别的补丁块形式 %T", raw)
	}
	return h, nil
}

func fieldAny(m map[string]any, keys ...string) any {
	for _, k := range keys {
		if v, ok := m[k]; ok {
			return v
		}
	}
	return nil
}

func numberField(m map[string]any, key string) (int, bool) {
	v, ok := m[key]
	if !ok {
		return 0, false
	}
	n, err := toInt(v)
	if err != nil {
		return 0, false
	}
	return n, true
}

// decodeInterval accepts a single number (start) or a [start, end] pair.
// A single number leaves end=0 so the caller can derive it from old lines.
func decodeInterval(v any) (start, end int, err error) {
	switch x := v.(type) {
	case json.Number:
		n, err := x.Int64()
		if err != nil {
			return 0, 0, fmt.Errorf("区间行号不是整数: %s", x)
		}
		return int(n), 0, nil
	case float64:
		return int(x), 0, nil
	case []any:
		if len(x) != 2 {
			return 0, 0, fmt.Errorf("区间必须是 [起, 止] 两个行号")
		}
		s, err := toInt(x[0])
		if err != nil {
			return 0, 0, fmt.Errorf("区间起点: %w", err)
		}
		e, err := toInt(x[1])
		if err != nil {
			return 0, 0, fmt.Errorf("区间止点: %w", err)
		}
		return s, e, nil
	case string:
		// Allow "2-4" / "2".
		s, e, ok := strings.Cut(x, "-")
		if !ok {
			n, err := strconv.Atoi(strings.TrimSpace(x))
			if err != nil {
				return 0, 0, fmt.Errorf("区间字符串无法解析: %q", x)
			}
			return n, 0, nil
		}
		si, err := strconv.Atoi(strings.TrimSpace(s))
		if err != nil {
			return 0, 0, fmt.Errorf("区间起点: %w", err)
		}
		ei, err := strconv.Atoi(strings.TrimSpace(e))
		if err != nil {
			return 0, 0, fmt.Errorf("区间止点: %w", err)
		}
		return si, ei, nil
	default:
		return 0, 0, fmt.Errorf("区间必须是行号或 [起,止] 数组")
	}
}

func toInt(v any) (int, error) {
	switch x := v.(type) {
	case json.Number:
		n, err := x.Int64()
		return int(n), err
	case float64:
		return int(x), nil
	case int:
		return x, nil
	case string:
		return strconv.Atoi(strings.TrimSpace(x))
	default:
		return 0, fmt.Errorf("不是整数: %v", v)
	}
}

// decodeLines accepts a single string (split on LF) or an array of
// strings. CR characters are stripped so contents exclude EOL bytes.
func decodeLines(v any) ([]string, error) {
	if v == nil {
		return nil, fmt.Errorf("缺少行内容")
	}
	switch x := v.(type) {
	case string:
		if x == "" {
			return []string{""}, nil
		}
		parts := strings.Split(x, "\n")
		for i := range parts {
			parts[i] = strings.TrimSuffix(parts[i], "\r")
		}
		return parts, nil
	case []any:
		out := make([]string, 0, len(x))
		for _, item := range x {
			s, ok := item.(string)
			if !ok {
				return nil, fmt.Errorf("行必须是字符串，得到 %T", item)
			}
			out = append(out, strings.TrimSuffix(s, "\r"))
		}
		return out, nil
	default:
		return nil, fmt.Errorf("行内容必须是字符串或字符串数组")
	}
}

func validateHunk(h *Hunk) error {
	if h.BaseStart < 1 {
		return fmt.Errorf("基线起始行号必须 >= 1")
	}
	if h.BaseEnd < h.BaseStart {
		return fmt.Errorf("基线区间止点 %d 小于起点 %d", h.BaseEnd, h.BaseStart)
	}
	if want := h.BaseEnd - h.BaseStart + 1; len(h.Old) != want {
		return fmt.Errorf("基线区间含 %d 行，但旧行给出 %d 行", want, len(h.Old))
	}
	if len(h.New) == 0 {
		return fmt.Errorf("新行不能为空（删除块请显式给出空字符串行）")
	}
	return nil
}

func parseTextPatch(data []byte) (*PatchFile, error) {
	text := string(data)
	text = strings.ReplaceAll(text, "\r\n", "\n")
	lines := strings.Split(text, "\n")
	pf := &PatchFile{Format: "line-patch-text/1"}
	var cur *Hunk
	flush := func() error {
		if cur == nil {
			return nil
		}
		if cur.BaseEnd == 0 {
			cur.BaseEnd = cur.BaseStart + len(cur.Old) - 1
		}
		if err := validateHunk(cur); err != nil {
			return err
		}
		pf.Hunks = append(pf.Hunks, *cur)
		cur = nil
		return nil
	}
	for ln, raw := range lines {
		line := strings.TrimSuffix(raw, "\r")
		trimmed := strings.TrimSpace(line)
		if trimmed == "" || strings.HasPrefix(trimmed, "#") {
			continue
		}
		if strings.HasPrefix(line, "@@") {
			if err := flush(); err != nil {
				return nil, err
			}
			start, end, err := parseTextRangeHeader(line)
			if err != nil {
				return nil, fmt.Errorf("第 %d 行: %w", ln+1, err)
			}
			cur = &Hunk{BaseStart: start, BaseEnd: end}
			continue
		}
		if cur == nil {
			return nil, fmt.Errorf("第 %d 行出现在任何 @@ 区间之前: %q", ln+1, line)
		}
		switch {
		case strings.HasPrefix(line, "-"):
			cur.Old = append(cur.Old, line[1:])
		case strings.HasPrefix(line, "+"):
			cur.New = append(cur.New, line[1:])
		default:
			return nil, fmt.Errorf("第 %d 行不是 -旧行/+新行: %q", ln+1, line)
		}
	}
	if err := flush(); err != nil {
		return nil, err
	}
	if len(pf.Hunks) == 0 {
		return nil, fmt.Errorf("文本补丁中没有任何 @@ 块")
	}
	return pf, nil
}

func parseTextRangeHeader(line string) (start, end int, err error) {
	inner := strings.TrimSpace(strings.TrimPrefix(line, "@@"))
	inner = strings.TrimSuffix(strings.TrimSpace(inner), "@@")
	inner = strings.TrimSpace(inner)
	// Accept "2", "2-4", "2,4", "2 - 4".
	inner = strings.ReplaceAll(inner, ",", "-")
	inner = strings.ReplaceAll(inner, " ", "")
	if s, e, ok := strings.Cut(inner, "-"); ok {
		start, err = strconv.Atoi(s)
		if err != nil {
			return 0, 0, fmt.Errorf("无法解析区间起点 %q", s)
		}
		end, err = strconv.Atoi(e)
		if err != nil {
			return 0, 0, fmt.Errorf("无法解析区间止点 %q", e)
		}
		return start, end, nil
	}
	start, err = strconv.Atoi(inner)
	if err != nil {
		return 0, 0, fmt.Errorf("无法解析 @@ 区间 %q", line)
	}
	return start, 0, nil
}
