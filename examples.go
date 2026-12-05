package main

import (
	_ "embed"
	"encoding/json"
)

//go:embed materials/grammar.json
var materialGrammarJSON []byte

//go:embed materials/cases.json
var materialCasesJSON []byte

// Example is one built-in grammar shown in the page selector.
type Example struct {
	ID          string   `json:"id"`
	Name        string   `json:"name"`
	Description string   `json:"description"`
	Expected    string   `json:"expected"`
	Tokens      []string `json:"tokens"`
	Grammar     any      `json:"grammar"`
}

type casesFile struct {
	Cases []struct {
		Name  string `json:"name"`
		Input struct {
			Rules  []string `json:"rules"`
			Tokens []string `json:"tokens"`
		} `json:"input"`
		Expected string `json:"expected"`
	} `json:"cases"`
}

func materialExpected(name string) string {
	var cf casesFile
	if err := json.Unmarshal(materialCasesJSON, &cf); err == nil {
		for _, c := range cf.Cases {
			if c.Name == name {
				return c.Expected
			}
		}
	}
	return ""
}

// Examples returns the curated grammars. The first one is the exact
// materials/grammar.json counterexample-to-the-LALR hypothesis: canonical
// LR(1) is conflict-free while merging the two c-reduce states creates
// reduce/reduce conflicts on d and e.
func Examples() []Example {
	var trapGrammar any
	_ = json.Unmarshal(materialGrammarJSON, &trapGrammar)

	return []Example{
		{
			ID:          "merge-trap",
			Name:        "① 合并陷阱：LR(1) 无冲突 → LALR 新增归约/归约（材料 grammar.json）",
			Description: "四条 S 产生式交叉搭配 a/b 与 d/e，A、B 都只推出 c。两个 LR(1) 状态核相同但前瞻交错；合并后 A→c 与 B→c 在 d、e 上同时归约。",
			Expected:    materialExpected("normal"),
			Tokens:      []string{"a", "c", "d"},
			Grammar:     trapGrammar,
		},
		{
			ID:          "ambiguous-expr",
			Name:        "② 文法本身歧义：E→E+E（LR(1) 本来就有移进/归约）",
			Description: "二义表达式文法。规范 LR(1) 的状态 IK 在 + 格同时有移进 E→E·+E 与归约 E→E+E·，属于原有冲突，不能算到合并头上。",
			Expected:    materialExpected("counterexample"),
			Tokens:      []string{"id", "+", "id", "+", "id"},
			Grammar: map[string]any{
				"terminals":    []string{"+", "id"},
				"nonterminals": []string{"E"},
				"start":        "E",
				"rules": []map[string]any{
					{"id": "e-add", "lhs": "E", "rhs": []string{"E", "+", "E"}},
					{"id": "e-id", "lhs": "E", "rhs": []string{"id"}},
				},
			},
		},
		{
			ID:          "epsilon-recovery",
			Name:        "③ ε 与间接 nullable、左递归收敛（材料 recovery）",
			Description: "S→A，A→aA | ε。空 rhs 是 ε；A 直接 nullable，闭包与空输入接受必须收敛；重复构建按项目集签名去重，不会无限生成状态。",
			Expected:    materialExpected("recovery"),
			Tokens:      []string{},
			Grammar: map[string]any{
				"terminals":    []string{"a"},
				"nonterminals": []string{"S", "A"},
				"start":        "S",
				"rules": []map[string]any{
					{"id": "r0", "lhs": "S", "rhs": []string{"A"}},
					{"id": "r1", "lhs": "A", "rhs": []string{"a", "A"}},
					{"id": "r2", "lhs": "A", "rhs": []string{}},
				},
			},
		},
		{
			ID:          "nullable-chain",
			Name:        "④ 间接 nullable 链：B→C，C→ε（S→AB）",
			Description: "A→a|ε，B→C，C→ε|c。B 经 C 间接 nullable；FIRST/闭包沿 nullable 链传播前瞻，空串与 a c 都应正确解析。",
			Expected:    "间接 nullable 正确收敛；空输入与 [a,c] 均可接受。",
			Tokens:      []string{"a", "c"},
			Grammar: map[string]any{
				"terminals":    []string{"a", "b", "c"},
				"nonterminals": []string{"S", "A", "B", "C"},
				"start":        "S",
				"rules": []map[string]any{
					{"id": "n-s", "lhs": "S", "rhs": []string{"A", "B"}},
					{"id": "n-a1", "lhs": "A", "rhs": []string{"a"}},
					{"id": "n-a2", "lhs": "A", "rhs": []string{}},
					{"id": "n-b", "lhs": "B", "rhs": []string{"C"}},
					{"id": "n-c1", "lhs": "C", "rhs": []string{}},
					{"id": "n-c2", "lhs": "C", "rhs": []string{"c"}},
				},
			},
		},
		{
			ID:          "clean-leftrec",
			Name:        "⑤ 无冲突左递归：E→E+id | id（可逐步回放）",
			Description: "只有一个运算符的左递归表达式文法，规范 LR(1) 与 LALR 都无冲突，可完整逐步解析 id+id+id，观察左结合归约。",
			Expected:    "两张表均无冲突；[id,+,id,+,id] 逐步解析到接受。",
			Tokens:      []string{"id", "+", "id", "+", "id"},
			Grammar: map[string]any{
				"terminals":    []string{"+", "id"},
				"nonterminals": []string{"E"},
				"start":        "E",
				"rules": []map[string]any{
					{"id": "l-add", "lhs": "E", "rhs": []string{"E", "+", "id"}},
					{"id": "l-id", "lhs": "E", "rhs": []string{"id"}},
				},
			},
		},
		{
			ID:          "dangling-else",
			Name:        "⑥ 悬垂 else：经典原有移进/归约",
			Description: "if C then S | if C then S else S | other。else 格同时有移进 else 与归约内层 S，是文法层面的经典二义冲突。",
			Expected:    "LR(1) 表在 else 格存在原有移进/归约冲突。",
			Tokens:      []string{"if", "c", "then", "if", "c", "then", "s", "else", "s"},
			Grammar: map[string]any{
				"terminals":    []string{"if", "then", "else", "c", "s"},
				"nonterminals": []string{"S", "C"},
				"start":        "S",
				"rules": []map[string]any{
					{"id": "d-if", "lhs": "S", "rhs": []string{"if", "C", "then", "S"}},
					{"id": "d-else", "lhs": "S", "rhs": []string{"if", "C", "then", "S", "else", "S"}},
					{"id": "d-other", "lhs": "S", "rhs": []string{"s"}},
					{"id": "d-c", "lhs": "C", "rhs": []string{"c"}},
				},
			},
		},
	}
}
