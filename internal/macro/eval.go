package macro

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"strconv"
	"strings"
	"unicode/utf8"
)

// Grant 是一个已授予附件的权限记录（由文档清单提供）。
type Grant struct {
	ID      string
	Name    string
	RelPath string
}

// Context 是一次宏解释的全部外部能力。所有字段权限与附件授权都由调用方
// （工作台服务）从文档清单注入；解释器自身不接触网络、命令或环境变量。
type Context struct {
	// Root 是工作区根目录的绝对路径，所有 write 路径都被限制在其中。
	Root string
	// DocumentRel 是源文档相对 Root 的斜杠路径。
	DocumentRel string
	// Fields 是当前源文档字段表；Run 会复制它，宏只在副本上修改。
	Fields map[string]any
	// AllowedFields 是文档清单中允许宏读写的字段名集合。
	AllowedFields map[string]bool
	// Grants 是文档清单中已授予的附件：id -> Grant。
	Grants map[string]Grant
	// LoadAttachment 读取授权附件的字节（服务端负责路径约束与哈希）。
	LoadAttachment func(g Grant) ([]byte, error)
}

// Run 解析并在文档字段副本上解释宏源码，返回完整的、具体的效果计划。
// 任何策略/权限错误都会以 *Reject 返回；语法错误以 *ParseError 返回。
// Run 不创建、不修改任何工作区文件。
func Run(src string, ctx *Context) (*Effect, error) {
	stmts, err := Parse(src)
	if err != nil {
		return nil, err
	}

	fields := make(map[string]any, len(ctx.Fields))
	for k, v := range ctx.Fields {
		fields[k] = v // 标量值即可；文档字段约定为扁平标量
	}

	r := &runner{
		ctx:    ctx,
		fields: fields,
		eff: &Effect{
			FieldReads:   []FieldRead{},
			FieldChanges: []FieldChange{},
			AttachReads:  []AttachRead{},
			FileWrites:   []FileWrite{},
			Ops:          []Op{},
		},
	}
	for _, st := range stmts {
		if err := r.execStmt(st); err != nil {
			return nil, err
		}
	}
	r.eff.StatementCount = len(stmts)
	r.eff.FinalFields = fields
	return r.eff, nil
}

type runner struct {
	ctx    *Context
	fields map[string]any
	eff    *Effect
}

func (r *runner) execStmt(st *CallStmt) error {
	switch st.Name {
	case "set":
		return r.execSet(st)
	case "write":
		return r.execWrite(st)
	case "read":
		keyVal, err := r.eval(st.Args[0])
		if err != nil {
			return err
		}
		_, err = r.readField(st.Line, FormatValue(keyVal))
		return err
	case "attach":
		idVal, err := r.eval(st.Args[0])
		if err != nil {
			return err
		}
		_, err = r.attach(st.Line, FormatValue(idVal))
		return err
	}
	return NewReject(issue(st.Line, CodePathInvalid, "未知指令 "+st.Name))
}

func (r *runner) execSet(st *CallStmt) error {
	keyVal, err := r.eval(st.Args[0])
	if err != nil {
		return err
	}
	key := FormatValue(keyVal)
	if key == "" {
		return NewReject(issue(st.Line, CodeFieldNotPermitted, "set 的字段名不能为空"))
	}
	if !r.ctx.AllowedFields[key] {
		return NewReject(issue(st.Line, CodeFieldNotPermitted,
			"字段 "+strconv.Quote(key)+" 未在文档清单的允许字段列表中，宏无权读写；请先在文档清单中授予该字段"))
	}
	newVal, err := r.eval(st.Args[1])
	if err != nil {
		return err
	}
	old, existed := r.fields[key]
	ch := FieldChange{
		Seq:     len(r.eff.FieldChanges) + 1,
		Line:    st.Line,
		Field:   key,
		Old:     old,
		New:     newVal,
		OldText: displayValue(old, existed),
		NewText: FormatValue(newVal),
	}
	r.eff.FieldChanges = append(r.eff.FieldChanges, ch)
	r.fields[key] = newVal
	r.eff.Ops = append(r.eff.Ops, Op{Kind: "set-field", Set: &SetFieldOp{Field: key, Value: newVal}})
	return nil
}

func (r *runner) execWrite(st *CallStmt) error {
	pathVal, err := r.eval(st.Args[0])
	if err != nil {
		return err
	}
	rel := FormatValue(pathVal)
	cleanRel, abs, iss := CheckWriteTargetAt(r.ctx.Root, r.ctx.DocumentRel, rel, st.Line)
	if iss != nil {
		return NewReject(*iss)
	}

	contentVal, err := r.eval(st.Args[1])
	if err != nil {
		return err
	}
	content := encodeContent(contentVal)
	sum := sha256.Sum256(content)
	hash := hex.EncodeToString(sum[:])

	fw := FileWrite{
		Seq:     len(r.eff.FileWrites) + 1,
		Line:    st.Line,
		RelPath: cleanRel,
		Content: content,
		Size:    len(content),
		SHA256:  hash,
		Preview: previewText(content),
	}
	r.eff.FileWrites = append(r.eff.FileWrites, fw)
	r.eff.Ops = append(r.eff.Ops, Op{Kind: "write-file", Write: &WriteFileOp{
		RelPath: cleanRel,
		Content: append([]byte(nil), content...),
		SHA256:  hash,
	}})
	_ = abs // 绝对路径在执行阶段由服务端重新解析校验
	return nil
}

func (r *runner) eval(e Expr) (any, error) {
	switch v := e.(type) {
	case *Literal:
		switch v.Kind {
		case LitString:
			return v.Str, nil
		case LitNumber:
			return v.Num, nil
		case LitBool:
			return v.Bool, nil
		default:
			return nil, nil
		}
	case *ConcatExpr:
		var b strings.Builder
		for _, p := range v.Parts {
			val, err := r.eval(p)
			if err != nil {
				return nil, err
			}
			b.WriteString(FormatValue(val))
		}
		return b.String(), nil
	case *CallExpr:
		arg, err := r.eval(v.Arg)
		if err != nil {
			return nil, err
		}
		key := FormatValue(arg)
		if v.Name == "read" {
			return r.readField(v.Line, key)
		}
		return r.attach(v.Line, key)
	}
	return nil, NewReject(issue(1, CodePathInvalid, "无法求值的表达式"))
}

func (r *runner) readField(line int, field string) (any, error) {
	if !r.ctx.AllowedFields[field] {
		return nil, NewReject(issue(line, CodeFieldNotPermitted,
			"字段 "+strconv.Quote(field)+" 未在文档清单的允许字段列表中，宏无权读取"))
	}
	val, ok := r.fields[field]
	if !ok {
		return nil, NewReject(issue(line, CodeFieldNotFound,
			"文档中不存在字段 "+strconv.Quote(field)+"（清单已授权但当前文档没有该字段）"))
	}
	r.eff.FieldReads = append(r.eff.FieldReads, FieldRead{
		Seq:   len(r.eff.FieldReads) + 1,
		Line:  line,
		Field: field,
	})
	return val, nil
}

func (r *runner) attach(line int, id string) (string, error) {
	g, ok := r.ctx.Grants[id]
	if !ok {
		return "", NewReject(issue(line, CodeAttachmentNotGranted,
			"附件 "+strconv.Quote(id)+" 未在文档清单中授予；宏只能引用已授予的附件"))
	}
	if r.ctx.LoadAttachment == nil {
		return "", NewReject(issue(line, CodeAttachmentReadFailed, "附件读取能力未配置"))
	}
	data, err := r.ctx.LoadAttachment(g)
	if err != nil {
		return "", NewReject(issue(line, CodeAttachmentReadFailed,
			"附件 "+strconv.Quote(id)+" 读取失败："+err.Error()))
	}
	sum := sha256.Sum256(data)
	r.eff.AttachReads = append(r.eff.AttachReads, AttachRead{
		Seq:     len(r.eff.AttachReads) + 1,
		Line:    line,
		ID:      id,
		Name:    g.Name,
		RelPath: g.RelPath,
		SHA256:  hex.EncodeToString(sum[:]),
		Size:    len(data),
	})
	return string(data), nil
}

// FormatValue 把宏值渲染为文本（用于拼接、路径与文件字节）。
func FormatValue(v any) string {
	switch x := v.(type) {
	case nil:
		return ""
	case string:
		return x
	case []byte:
		return string(x)
	case bool:
		if x {
			return "true"
		}
		return "false"
	case float64:
		return strconv.FormatFloat(x, 'f', -1, 64)
	case int:
		return strconv.Itoa(x)
	case int64:
		return strconv.FormatInt(x, 10)
	default:
		return fmt.Sprint(x)
	}
}

func displayValue(v any, existed bool) string {
	if !existed {
		return "<不存在>"
	}
	if v == nil {
		return "null"
	}
	return FormatValue(v)
}

// encodeContent 把 write 的内容表达式值编码为文件字节。
func encodeContent(v any) []byte {
	if s, ok := v.(string); ok {
		return []byte(s)
	}
	return []byte(FormatValue(v))
}

// previewText 生成计划界面里的内容预览（截断到 240 个 rune）。
func previewText(b []byte) string {
	s := string(b)
	if !utf8.ValidString(s) {
		s = strings.ToValidUTF8(s, "�")
	}
	const maxRunes = 240
	runes := []rune(s)
	if len(runes) <= maxRunes {
		return s
	}
	return string(runes[:maxRunes]) + "…（已截断，完整内容以计划哈希绑定）"
}
