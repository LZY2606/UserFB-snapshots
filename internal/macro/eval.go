package macro

import (
	"strings"
)

// FieldSet 是一条 set 指令的求值结果（具体值已确定）。
type FieldSet struct {
	Line  int    `json:"line"`
	Key   string `json:"key"`
	Value string `json:"value"`
}

// FileWrite 是一条 write 指令的求值结果：路径与内容都已是确定字符串，
// 解释器不触碰文件系统。
type FileWrite struct {
	Line    int    `json:"line"`
	Path    string `json:"path"`
	Content string `json:"content"`
}

// AttachmentUse 记录一次 attach 引用及其内容指纹，供计划与界面展示。
type AttachmentUse struct {
	ID      string `json:"id"`
	Ref     string `json:"ref"`
	Content string `json:"content"`
	SHA256  string `json:"sha256"`
	Bytes   int    `json:"bytes"`
}

// Effect 是宏在副本上解释后得到的全部具体效果。
type Effect struct {
	Sets           []FieldSet      `json:"sets"`
	Writes         []FileWrite     `json:"writes"`
	Attachments    []AttachmentUse `json:"attachments"`
	DirectiveCount int             `json:"directiveCount"`
}

// AttachmentInfo 是权限解析器返回的已授权附件内容。
type AttachmentInfo struct {
	Ref     string
	Content string
	SHA256  string
	Bytes   int
}

// AttachmentResolver 由 workbench 层实现：负责清单登记、授予状态与路径策略。
type AttachmentResolver interface {
	ResolveAttachment(id string) (AttachmentInfo, error)
}

// Env 是解释执行环境。
type Env struct {
	// Fields 是源文档字段的快照（key -> value）。
	Fields map[string]string
	// AllowedFields 是文档清单列出的字段权限；nil 表示不做字段白名单
	// （仅用于单元测试等受控场景；工作台始终传入清单权限）。
	AllowedFields map[string]bool
	// Attachments 解析 attach(id)。
	Attachments AttachmentResolver
}

// Evaluator 持有文档副本上的字段工作区。
type Evaluator struct {
	env    *Env
	values map[string]string
	effect *Effect
}

// Evaluate 在文档副本上顺序执行已解析语句，产出完整效果。
// 任一指令出错即中止并返回 *Error；因为此时尚未生成计划、更未执行任何写入。
func Evaluate(stmts []*Stmt, env *Env) (*Effect, *Error) {
	if env == nil {
		return nil, macroError(0, 0, "解释环境为空")
	}
	ev := &Evaluator{
		env:    env,
		values: make(map[string]string, len(env.Fields)),
		effect: &Effect{},
	}
	for k, v := range env.Fields {
		ev.values[k] = v
	}
	for _, st := range stmts {
		ev.effect.DirectiveCount++
		if err := ev.execStmt(st); err != nil {
			return nil, err
		}
	}
	// 附件引用按出现顺序去重，便于计划展示。
	seen := map[string]bool{}
	uniq := make([]AttachmentUse, 0, len(ev.effect.Attachments))
	for _, u := range ev.effect.Attachments {
		if seen[u.Ref] {
			continue
		}
		seen[u.Ref] = true
		uniq = append(uniq, u)
	}
	ev.effect.Attachments = uniq
	return ev.effect, nil
}

func (ev *Evaluator) execStmt(st *Stmt) *Error {
	call := st.Call
	switch st.Name {
	case NameSet:
		key, err := ev.argName(call.Args[0])
		if err != nil {
			return withCallPos(call, err)
		}
		if ev.env.AllowedFields != nil && !ev.env.AllowedFields[key] {
			return macroError(call.Line, call.NameCol,
				"字段 %q 未在文档清单的字段权限中列出，set/read 均被拒绝", key)
		}
		val, err := ev.evalString(call.Args[1])
		if err != nil {
			return withCallPos(call, err)
		}
		ev.values[key] = val // 后续 read 能看到本次修改（副本语义）
		ev.effect.Sets = append(ev.effect.Sets, FieldSet{Line: st.Line, Key: key, Value: val})
	case NameWrite:
		path, err := ev.evalString(call.Args[0])
		if err != nil {
			return withCallPos(call, err)
		}
		content, err := ev.evalString(call.Args[1])
		if err != nil {
			return withCallPos(call, err)
		}
		ev.effect.Writes = append(ev.effect.Writes, FileWrite{Line: st.Line, Path: path, Content: content})
	}
	return nil
}

// argName 解析字段名/附件 id 参数：字符串、裸标识符或任意可求值表达式均可，
// 最终都得到一个确定的名称字符串。
func (ev *Evaluator) argName(e Expr) (string, *Error) {
	if id, ok := e.(*IdentExpr); ok {
		return id.Name, nil
	}
	return ev.evalString(e)
}

func (ev *Evaluator) evalString(e Expr) (string, *Error) {
	switch v := e.(type) {
	case *StringLit:
		return v.Value, nil
	case *IdentExpr:
		// 裸标识符按字面量处理（本语言没有变量）。
		return v.Name, nil
	case *ConcatExpr:
		var sb strings.Builder
		for _, p := range v.Parts {
			s, err := ev.evalString(p)
			if err != nil {
				return "", err
			}
			sb.WriteString(s)
		}
		return sb.String(), nil
	case *CallExpr:
		return ev.evalCall(v)
	default:
		return "", macroError(0, 0, "不支持的表达式")
	}
}

func (ev *Evaluator) evalCall(call *CallExpr) (string, *Error) {
	switch call.Name {
	case NameRead:
		if len(call.Args) != 1 {
			return "", macroError(call.Line, call.NameCol, "read 需要 1 个参数：read(字段名)")
		}
		key, err := ev.argName(call.Args[0])
		if err != nil {
			return "", withCallPos(call, err)
		}
		if ev.env.AllowedFields != nil && !ev.env.AllowedFields[key] {
			return "", macroError(call.Line, call.NameCol,
				"字段 %q 未在文档清单的字段权限中列出，read 被拒绝", key)
		}
		val, ok := ev.values[key]
		if !ok {
			return "", macroError(call.Line, call.NameCol, "当前文档不存在字段 %q", key)
		}
		return val, nil
	case NameAttach:
		if len(call.Args) != 1 {
			return "", macroError(call.Line, call.NameCol, "attach 需要 1 个参数：attach(附件 id 或工作区相对路径)")
		}
		if ev.env.Attachments == nil {
			return "", macroError(call.Line, call.NameCol, "附件解析器未配置")
		}
		id, err := ev.argName(call.Args[0])
		if err != nil {
			return "", withCallPos(call, err)
		}
		info, aerr := ev.env.Attachments.ResolveAttachment(id)
		if aerr != nil {
			return "", macroError(call.Line, call.NameCol, "%s", aerr.Error())
		}
		ev.effect.Attachments = append(ev.effect.Attachments, AttachmentUse{
			ID: id, Ref: info.Ref, Content: info.Content, SHA256: info.SHA256, Bytes: info.Bytes,
		})
		return info.Content, nil
	case NameSet, NameWrite:
		return "", macroError(call.Line, call.NameCol, "%s 是指令语句，不能作为表达式的值使用", call.Name)
	default:
		// 白名单之外的任何名字（含试图伪装成 http.get / exec 的写法）一律拒绝。
		return "", macroError(call.Line, call.NameCol,
			"未知指令/函数 %q：本解释器仅允许 read()、set()、write()、attach()；不提供系统命令或网络请求能力",
			call.Name)
	}
}

func withCallPos(call *CallExpr, e *Error) *Error {
	if e.Line == 0 {
		e.Line = call.Line
		e.Col = call.NameCol
	}
	return e
}
