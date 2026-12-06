package debuglab

import "fmt"

// FunctionRange 是源码中一个顶层 fn 声明的精确范围与切片。
type FunctionRange struct {
	Name        string `json:"name"`
	Source      string `json:"source"`
	StartLine   int    `json:"startLine"`
	EndLine     int    `json:"endLine"`
	StartOffset int    `json:"startOffset"`
	EndOffset   int    `json:"endOffset"`
}

// scanFunctions 基于词法 token 找出所有顶层函数的精确文本范围。
func scanFunctions(source string) ([]*FunctionRange, error) {
	toks, err := Lex(source)
	if err != nil {
		return nil, err
	}
	var ranges []*FunctionRange
	braceDepth := 0
	var pending *FunctionRange
	// pendingOpenDepth 记录函数开头 '{' 之后的深度基准。
	for idx := 0; idx < len(toks); idx++ {
		t := toks[idx]
		if t.Kind == TokPunct && t.Text == "{" {
			braceDepth++
			if pending != nil && pending.EndOffset == 0 {
				// 进入函数体；匹配的 } 会把 EndOffset 置上。
				_ = t
			}
			continue
		}
		if t.Kind == TokPunct && t.Text == "}" {
			braceDepth--
			if pending != nil && pending.EndOffset == 0 && braceDepth == 0 {
				pending.EndOffset = t.Offset + 1
				pending.EndLine = t.Line
				pending.Source = source[pending.StartOffset:pending.EndOffset]
				ranges = append(ranges, pending)
				pending = nil
			}
			continue
		}
		if braceDepth == 0 && t.Kind == TokKeyword && t.Text == "fn" && pending == nil {
			// 下一个 Ident 是函数名。
			name := ""
			for j := idx + 1; j < len(toks) && j < idx+4; j++ {
				if toks[j].Kind == TokIdent {
					name = toks[j].Text
					break
				}
			}
			if name != "" {
				pending = &FunctionRange{
					Name:        name,
					StartLine:   t.Line,
					StartOffset: t.Offset,
				}
			}
		}
	}
	return ranges, nil
}

// LocateFunctionAt 返回包含指定行（1-based）的顶层函数。
func LocateFunctionAt(source string, line int) (*FunctionRange, error) {
	ranges, err := scanFunctions(source)
	if err != nil {
		return nil, err
	}
	for _, r := range ranges {
		if line >= r.StartLine && line <= r.EndLine {
			return r, nil
		}
	}
	if len(ranges) == 0 {
		return nil, fmt.Errorf("没有在源码中找到任何顶层 fn 声明")
	}
	return nil, fmt.Errorf("第 %d 行不在任何顶层函数内（可把光标放到要替换的 fn 中）", line)
}

// ExtractFunction 按名字返回顶层函数的精确切片。
func ExtractFunction(source, name string) (*FunctionRange, error) {
	ranges, err := scanFunctions(source)
	if err != nil {
		return nil, err
	}
	for _, r := range ranges {
		if r.Name == name {
			return r, nil
		}
	}
	return nil, fmt.Errorf("源码中找不到函数 %q", name)
}
