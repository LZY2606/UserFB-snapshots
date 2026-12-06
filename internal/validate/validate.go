// Package validate normalizes and validates orchestration definitions.
// It is shared by the HTTP API and the in-process test driver so every
// entry point enforces the same action whitelist.
package validate

import (
	"fmt"
	"strings"

	"flowprototype/internal/expr"
	"flowprototype/internal/model"
)

// NormalizeFlow validates f in place and converts decoded JSON values into
// strongly typed int64/bool values.
func NormalizeFlow(f *model.Flow) error {
	if f == nil {
		return fmt.Errorf("流程为空")
	}
	f.Name = strings.TrimSpace(f.Name)
	if f.Name == "" {
		return fmt.Errorf("流程名称不能为空")
	}
	if len(f.Pages) == 0 {
		return fmt.Errorf("流程至少需要一个页面")
	}
	if strings.TrimSpace(f.StartPageID) == "" {
		return fmt.Errorf("必须指定起始页面")
	}

	vars := make(map[string]*model.Variable, len(f.Variables))
	varIDs := map[string]bool{}
	for i := range f.Variables {
		v := &f.Variables[i]
		v.ID = strings.TrimSpace(v.ID)
		v.Name = strings.TrimSpace(v.Name)
		if v.ID == "" {
			return fmt.Errorf("第 %d 个变量缺少 id", i+1)
		}
		if vars[v.ID] != nil {
			return fmt.Errorf("变量 id 重复：%s", v.ID)
		}
		if v.Name == "" {
			v.Name = v.ID
		}
		v.Type = model.VarType(strings.TrimSpace(string(v.Type)))
		if v.Type != model.VarInt && v.Type != model.VarBool {
			return fmt.Errorf("变量 %s 的类型只能是 int 或 bool", v.ID)
		}
		nv, err := normalizeTypedValue(v.Initial, v.Type)
		if err != nil {
			return fmt.Errorf("变量 %s 的初始值无效：%w", v.ID, err)
		}
		v.Initial = nv
		vars[v.ID] = v
		varIDs[v.ID] = true
	}

	pageIDs := map[string]bool{}
	for _, p := range f.Pages {
		pid := strings.TrimSpace(p.ID)
		if pid == "" {
			return fmt.Errorf("存在缺少 id 的页面")
		}
		if pageIDs[pid] {
			return fmt.Errorf("页面 id 重复：%s", pid)
		}
		pageIDs[pid] = true
	}
	for pi := range f.Pages {
		p := &f.Pages[pi]
		p.ID = strings.TrimSpace(p.ID)
		p.Title = strings.TrimSpace(p.Title)
		if p.Title == "" {
			p.Title = p.ID
		}
		btnIDs := map[string]bool{}
		for bi := range p.Buttons {
			b := &p.Buttons[bi]
			b.ID = strings.TrimSpace(b.ID)
			b.Label = strings.TrimSpace(b.Label)
			if b.ID == "" {
				return fmt.Errorf("页面 %s 的第 %d 个按钮缺少 id", p.ID, bi+1)
			}
			if btnIDs[b.ID] {
				return fmt.Errorf("页面 %s 内按钮 id 重复：%s", p.ID, b.ID)
			}
			btnIDs[b.ID] = true
			if b.Label == "" {
				return fmt.Errorf("按钮 %s 缺少文案", b.ID)
			}
			if b.Style == "" {
				b.Style = "primary"
			}
			switch b.Style {
			case "primary", "secondary", "danger", "ghost":
			default:
				b.Style = "primary"
			}
			actionIDs := map[string]bool{}
			for ai := range b.Actions {
				a := &b.Actions[ai]
				a.ID = strings.TrimSpace(a.ID)
				if a.ID == "" {
					a.ID = fmt.Sprintf("%s_a%d", b.ID, ai+1)
				}
				if actionIDs[a.ID] {
					return fmt.Errorf("按钮 %s 的动作 id 重复：%s", b.ID, a.ID)
				}
				actionIDs[a.ID] = true
				if err := normalizeAction(a, vars, pageIDs, varIDs); err != nil {
					return fmt.Errorf("页面 %s / 按钮 %s / 动作 %s：%w", p.ID, b.ID, a.ID, err)
				}
			}
		}
	}
	if !pageIDs[f.StartPageID] {
		return fmt.Errorf("起始页面 %q 不存在", f.StartPageID)
	}
	return nil
}

func normalizeAction(a *model.Action, vars map[string]*model.Variable, pageIDs, varIDs map[string]bool) error {
	a.Kind = model.ActionKind(strings.TrimSpace(string(a.Kind)))
	switch a.Kind {
	case model.ActionSet:
		v, ok := vars[a.VarID]
		if !ok {
			return fmt.Errorf("赋值目标变量 %q 不存在", a.VarID)
		}
		a.Expr = strings.TrimSpace(a.Expr)
		if a.Expr != "" {
			if err := expr.CheckSyntax(a.Expr, varIDs); err != nil {
				return fmt.Errorf("赋值表达式无效：%w", err)
			}
			// Type-check the expression shape against the target type by
			// evaluating it on a zero environment of the right shape.
			env := expr.Env{}
			for id, vv := range vars {
				if vv.Type == model.VarInt {
					env[id] = int64(0)
				} else {
					env[id] = false
				}
			}
			if v.Type == model.VarInt {
				if _, err := expr.EvalInt(a.Expr, env); err != nil {
					return err
				}
				a.Value = nil
			} else {
				got, err := expr.EvalAny(a.Expr, env)
				if err != nil {
					return err
				}
				if _, ok := got.(bool); !ok {
					return fmt.Errorf("布尔变量 %s 的赋值表达式必须结果为布尔值", a.VarID)
				}
				a.Value = nil
			}
			return nil
		}
		nv, err := normalizeTypedValue(a.Value, v.Type)
		if err != nil {
			return fmt.Errorf("赋值字面量无效：%w", err)
		}
		a.Value = nv
		return nil

	case model.ActionGoto:
		if a.PageID == "" {
			return fmt.Errorf("跳转动作缺少目标页面")
		}
		if !pageIDs[a.PageID] {
			return fmt.Errorf("跳转目标页面 %q 不存在", a.PageID)
		}
		a.Condition = strings.TrimSpace(a.Condition)
		if a.Condition != "" {
			if err := expr.CheckSyntax(a.Condition, varIDs); err != nil {
				return fmt.Errorf("条件表达式无效：%w", err)
			}
			env := expr.Env{}
			for id, vv := range vars {
				if vv.Type == model.VarInt {
					env[id] = int64(0)
				} else {
					env[id] = false
				}
			}
			if _, err := expr.EvalBool(a.Condition, env); err != nil {
				return err
			}
		}
		return nil

	case model.ActionRequest:
		a.Command = strings.TrimSpace(a.Command)
		if a.Command == "" {
			return fmt.Errorf("设备请求缺少 command")
		}
		if a.Params != nil {
			for k, v := range a.Params {
				nv, err := normalizeParamValue(v)
				if err != nil {
					return fmt.Errorf("参数 %s：%w", k, err)
				}
				a.Params[k] = nv
			}
		}
		return nil

	default:
		return fmt.Errorf("不支持的动作类型 %q（只允许 set / goto / request）", a.Kind)
	}
}

func normalizeTypedValue(v any, t model.VarType) (any, error) {
	switch t {
	case model.VarInt:
		switch n := v.(type) {
		case int:
			return int64(n), nil
		case int64:
			return n, nil
		case float64:
			if n != float64(int64(n)) {
				return nil, fmt.Errorf("整数变量需要整数值，得到 %v", v)
			}
			return int64(n), nil
		case jsonNumber:
			i, err := n.Int64()
			if err != nil {
				return nil, fmt.Errorf("整数变量需要整数值")
			}
			return i, nil
		case nil:
			return int64(0), nil
		default:
			return nil, fmt.Errorf("整数变量需要数字，得到 %T", v)
		}
	case model.VarBool:
		b, ok := v.(bool)
		if !ok {
			return nil, fmt.Errorf("布尔变量需要 true/false，得到 %T", v)
		}
		return b, nil
	}
	return nil, fmt.Errorf("未知变量类型 %q", t)
}

func normalizeParamValue(v any) (any, error) {
	switch n := v.(type) {
	case float64:
		if n == float64(int64(n)) {
			return int64(n), nil
		}
		return n, nil
	case int, int64, bool, string, nil:
		return v, nil
	case jsonNumber:
		if i, err := n.Int64(); err == nil {
			return i, nil
		}
		return n.Float64()
	default:
		return nil, fmt.Errorf("参数只支持整数、布尔或字符串")
	}
}

// jsonNumber mirrors encoding/json.Number without importing it in the
// signature switch (the concrete type satisfies the interface).
type jsonNumber interface {
	Int64() (int64, error)
	Float64() (float64, error)
}
