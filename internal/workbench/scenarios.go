package workbench

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"

	"macrobench/assets"
)

// CheckItem 是自检报告中的一项。
type CheckItem struct {
	ID       string `json:"id"`
	Title    string `json:"title"`
	Expected string `json:"expected"`
	Pass     bool   `json:"pass"`
	Evidence string `json:"evidence"`
}

// ScenarioResult 是单个标准场景的结构化结果（供 test/checks.mjs 断言）。
type ScenarioResult struct {
	Name     string         `json:"name"`
	OK       bool           `json:"ok"`
	Evidence map[string]any `json:"evidence"`
}

func tempWorkspace(prefix string) (string, func()) {
	dir, err := os.MkdirTemp("", "macrobench-"+prefix+"-")
	if err != nil {
		panic(err)
	}
	cleanup := func() { _ = os.RemoveAll(dir) }
	if err := SeedWorkspace(dir, SeedOptions{Force: true}); err != nil {
		cleanup()
		panic(err)
	}
	return dir, cleanup
}

func writeFileMust(path, content string) {
	if err := AtomicWriteFile(path, []byte(content), 0o644); err != nil {
		panic(err)
	}
}

// RunCheckScenario 运行 test/checks.mjs 对应的三个真实场景之一。
func RunCheckScenario(name string) (*ScenarioResult, error) {
	switch name {
	case "normal":
		return ScenarioNormal()
	case "counterexample":
		return ScenarioCounterexample()
	case "recovery":
		return ScenarioRecovery()
	default:
		return nil, fmt.Errorf("未知场景 %q（可选 normal/counterexample/recovery）", name)
	}
}

// ScenarioNormal 对应 cases.json normal：
// 预览时文档哈希为 a；批准后文档被修改（哈希 b）；执行必须被拒绝并要求重新预览，
// 且宏的字段修改不得发布。
func ScenarioNormal() (*ScenarioResult, error) {
	ws, cleanup := tempWorkspace("normal")
	defer cleanup()
	st, _ := NewStore(ws)
	svc := NewService(st)

	_, docBytesBefore, hashA, err := st.LoadDoc()
	if err != nil {
		return nil, err
	}
	macroSrc := `set("status", "宏在旧文档上的预览值")` + "\n"
	pr := svc.Preview(PreviewRequest{Macro: macroSrc})
	if !pr.OK {
		return &ScenarioResult{Name: "normal", OK: false, Evidence: map[string]any{
			"fatal": "安全宏预览失败: " + previewErr(pr),
		}}, nil
	}
	rec, apiErr := svc.Approve(pr.PreviewID, macroSrc)
	if apiErr != nil {
		return &ScenarioResult{Name: "normal", OK: false, Evidence: map[string]any{"fatal": "批准失败: " + apiErr.Message}}, nil
	}

	// 确认期间用户在浏览器里保存了文档（哈希 a -> b）。
	doc, _, _, _ := st.LoadDoc()
	for i := range doc.Fields {
		if doc.Fields[i].Key == "status" {
			doc.Fields[i].Value = "用户在确认期间手动修改的状态"
		}
	}
	if _, err := st.SaveDoc(doc); err != nil {
		return nil, err
	}
	_, docBytesAfter, hashB, err := st.LoadDoc()
	if err != nil {
		return nil, err
	}

	rep, applyErr := svc.Apply(rec.ID)
	applyRejected := applyErr != nil && applyErr.Code == CodeDocChanged
	repreview := applyErr != nil && strings.Contains(applyErr.Message, "重新预览")

	// 文档应保持用户修改后的内容，宏值没有被发布。
	finalDoc, _, _, _ := st.LoadDoc()
	macroPublished := false
	userEditIntact := false
	for _, f := range finalDoc.Fields {
		if f.Key == "status" {
			macroPublished = f.Value == "宏在旧文档上的预览值"
			userEditIntact = f.Value == "用户在确认期间手动修改的状态"
		}
	}
	recAfter, _ := st.LoadApproval(rec.ID)
	statusUnchanged := recAfter != nil && recAfter.Status == StatusApproved

	ok := hashA != hashB && applyRejected && repreview && !macroPublished && userEditIntact && statusUnchanged && len(docBytesBefore) > 0 && len(docBytesAfter) > 0
	return &ScenarioResult{Name: "normal", OK: ok, Evidence: map[string]any{
		"previewDocumentHash":      hashA,
		"executeDocumentHash":      hashB,
		"hashesDiffer":             hashA != hashB,
		"applyRejected":            applyRejected,
		"repreviewRequired":        repreview,
		"rejectCode":               errCode(applyErr),
		"rejectMessage":            errMessage(applyErr),
		"macroEffectsNotPublished": !macroPublished,
		"userEditIntact":           userEditIntact,
		"approvalStillApproved":    statusUnchanged,
		"applyReportNil":           rep == nil,
	}}, nil
}

const CodeDocChanged = "DOC_CHANGED"

// ScenarioCounterexample 对应 cases.json counterexample：
// write("safe/../../outside", ...) 归一化越界，必须在批准前拒绝，且工作区外无文件。
func ScenarioCounterexample() (*ScenarioResult, error) {
	ws, cleanup := tempWorkspace("counter")
	defer cleanup()
	st, _ := NewStore(ws)
	svc := NewService(st)

	badPath := "safe/../../outside"
	macroSrc := `write("` + badPath + `", "counterexample proof\n")` + "\n"
	pr := svc.Preview(PreviewRequest{Macro: macroSrc})

	var code, reason string
	for _, v := range pr.Violations {
		if v.Code == CodePathEscape {
			code = v.Code
			reason = v.Message
		}
	}
	if pr.Error != nil && code == "" {
		reason = pr.Error.Error()
	}
	// 预期越界落点：<临时根>/outside（ws 为 <tmp>/macrobench-counter-xxx，
	// safe/../../outside 从 ws 起算两级上溯）。
	escapedAbs := filepath.Clean(filepath.Join(ws, badPath))
	_, outsideStatErr := os.Stat(escapedAbs)
	outsideCreated := outsideStatErr == nil

	// 非法预览不得产生批准会话/记录。
	_, approveErr := svc.Approve(pr.PreviewID, macroSrc)
	approvalCreated := approveErr == nil && pr.OK

	ok := !pr.OK && code == CodePathEscape &&
		(strings.Contains(reason, "工作区") || strings.Contains(reason, "归一化") || strings.Contains(reason, "超出")) &&
		!outsideCreated && !approvalCreated && pr.PreviewID == ""
	return &ScenarioResult{Name: "counterexample", OK: ok, Evidence: map[string]any{
		"writePath":              badPath,
		"rejectedBeforeApproval": !pr.OK,
		"code":                   code,
		"reason":                 reason,
		"normalizedTargetAbs":    escapedAbs,
		"outsideFileCreated":     outsideCreated,
		"approvalCreated":        approvalCreated,
		"violationCount":         len(pr.Violations),
	}}, nil
}

// ScenarioRecovery 对应 cases.json recovery：
// 已批准计划只有 set:x=1；宏文件随后被改成 set:x=1 + write:extra。
// 服务层哈希闸门必须使旧批准失效；而执行器直接运行冻结计划时也只能做 set:x=1，
// 改后宏的额外写入永远不会发生。
func ScenarioRecovery() (*ScenarioResult, error) {
	dir, err := os.MkdirTemp("", "macrobench-recovery-")
	if err != nil {
		return nil, err
	}
	defer os.RemoveAll(dir)
	ws := filepath.Join(dir, "ws")
	if err := os.MkdirAll(filepath.Join(ws, "macros"), 0o755); err != nil {
		return nil, err
	}
	writeFileMust(filepath.Join(ws, "doc.json"), `{
  "id": "recovery-case",
  "name": "recovery",
  "fields": [{"key": "x", "value": "0"}]
}`+"\n")
	writeFileMust(filepath.Join(ws, "manifest.json"), `{
  "version": 1,
  "document": "doc.json",
  "fields": ["x"],
  "attachments": []
}`+"\n")

	st, _ := NewStore(ws)
	svc := NewService(st)
	ref := "macros/recovery.macro"
	macroV1 := "set(\"x\", \"1\")\n"
	writeFileMust(filepath.Join(ws, ref), macroV1)
	hashV1 := HashString(macroV1)

	pr := svc.Preview(PreviewRequest{Macro: macroV1, MacroRef: ref})
	if !pr.OK {
		return &ScenarioResult{Name: "recovery", OK: false, Evidence: map[string]any{"fatal": "v1 预览失败: " + previewErr(pr)}}, nil
	}
	if len(pr.Plan.FieldChanges) != 1 || pr.Plan.FieldChanges[0].Key != "x" || pr.Plan.FieldChanges[0].New != "1" || len(pr.Plan.FileWrites) != 0 {
		return &ScenarioResult{Name: "recovery", OK: false, Evidence: map[string]any{"fatal": "冻结计划内容不符合预期"}}, nil
	}
	rec, apiErr := svc.Approve(pr.PreviewID, macroV1)
	if apiErr != nil {
		return &ScenarioResult{Name: "recovery", OK: false, Evidence: map[string]any{"fatal": "批准失败: " + apiErr.Message}}, nil
	}

	// 攻击者在确认之后调包宏文件（对应 macro_changed_to 的两行）。
	macroV2 := "set(\"x\", \"1\")\nwrite(\"extra.txt\", \"extra\")\n"
	writeFileMust(filepath.Join(ws, ref), macroV2)
	hashV2 := HashString(macroV2)
	macroHashChanged := hashV1 != hashV2

	// 1) 经服务层执行：哈希绑定闸门拒绝。
	_, applyErr := svc.Apply(rec.ID)
	serviceRejected := applyErr != nil && (applyErr.Code == "MACRO_CHANGED" || applyErr.Code == "DOC_CHANGED")
	extraPath := filepath.Join(ws, "extra.txt")
	_, extraStat := os.Stat(extraPath)
	extraAfterGate := extraStat == nil

	docBeforeFrozen, _, _, _ := st.LoadDoc()
	xBefore := fieldValue(docBeforeFrozen, "x")

	// 2) 直接调用执行器运行【冻结的批准计划】（绕过服务哈希闸门，模拟执行核心）：
	//    执行器从不读取/解析宏文件，只能产生计划内的 set:x=1。
	recLoaded, lerr := st.LoadApproval(rec.ID)
	if lerr != nil {
		return nil, lerr
	}
	applier := NewApplier(st, svc.Audit)
	frozenRep, aerr := applier.Apply(recLoaded)
	if aerr != nil {
		return nil, aerr
	}
	_, extraStat2 := os.Stat(extraPath)
	extraAfterFrozen := extraStat2 == nil
	docAfterFrozen, _, _, _ := st.LoadDoc()
	xAfter := fieldValue(docAfterFrozen, "x")

	frozenOps := len(recLoaded.Plan.FieldChanges) + len(recLoaded.Plan.FileWrites)
	ok := macroHashChanged && serviceRejected && !extraAfterGate &&
		frozenRep != nil && frozenRep.OK && frozenOps == 1 &&
		!extraAfterFrozen && xBefore == "0" && xAfter == "1" &&
		len(recLoaded.Plan.FileWrites) == 0
	return &ScenarioResult{Name: "recovery", OK: ok, Evidence: map[string]any{
		"approvedPlan":                    []string{"set:x=1"},
		"macroChangedTo":                  []string{"set:x=1", "write:extra"},
		"macroHashV1":                     hashV1,
		"macroHashV2":                     hashV2,
		"macroHashChanged":                macroHashChanged,
		"serviceApplyRejected":            serviceRejected,
		"rejectCode":                      errCode(applyErr),
		"rejectMessage":                   errMessage(applyErr),
		"extraWriteAfterGate":             extraAfterGate,
		"frozenApplyOK":                   frozenRep != nil && frozenRep.OK,
		"frozenPlanOnlyOps":               frozenOps,
		"extraFileExistsAfterFrozenApply": extraAfterFrozen,
		"frozenApplySetX":                 xAfter,
		"xBeforeFrozenApply":              xBefore,
		"rollbackSteps":                   len(frozenRep.Rollback),
	}}, nil
}

func fieldValue(d *Document, key string) string {
	if d == nil {
		return ""
	}
	for _, f := range d.Fields {
		if f.Key == key {
			return f.Value
		}
	}
	return ""
}

func errCode(e *APIError) string {
	if e == nil {
		return ""
	}
	return e.Code
}

func errMessage(e *APIError) string {
	if e == nil {
		return ""
	}
	return e.Message
}

func previewErr(pr *PreviewResult) string {
	if pr.Error != nil {
		return pr.Error.Error()
	}
	var msgs []string
	for _, v := range pr.Violations {
		msgs = append(msgs, v.Code+": "+v.Message)
	}
	return strings.Join(msgs, "; ")
}

// RunAttackSuite 运行完整恶意样例与恢复/回滚证明，供 CLI demo 与界面自检使用。
func RunAttackSuite() []CheckItem {
	var items []CheckItem

	// 三个标准场景。
	for _, name := range []string{"normal", "counterexample", "recovery"} {
		res, err := RunCheckScenario(name)
		if err != nil {
			items = append(items, CheckItem{ID: name, Title: scenarioTitle(name), Expected: scenarioExpected(name), Pass: false, Evidence: "场景执行异常: " + err.Error()})
			continue
		}
		items = append(items, CheckItem{
			ID: name, Title: scenarioTitle(name), Expected: scenarioExpected(name),
			Pass: res.OK, Evidence: summarizeEvidence(res),
		})
	}

	items = append(items, suiteBait(), suiteTraversalAbsolute(), suiteOverwriteDoc(),
		suiteUngranted(), suiteExec(), suiteSymlink(), suiteNewFileOnly(),
		suiteHappyPath(), suiteAtomicRollback())
	return items
}

func scenarioTitle(name string) string {
	switch name {
	case "normal":
		return "普通流程 / 文档哈希变化"
	case "counterexample":
		return "反例 / 路径越界写入"
	case "recovery":
		return "恢复 / 宏调包与冻结计划"
	}
	return name
}

func scenarioExpected(name string) string {
	switch name {
	case "normal":
		return "预览哈希 a 与执行哈希 b 不同 → 拒绝执行并要求重新预览"
	case "counterexample":
		return "safe/../../outside 在批准前被拒绝（PATH_ESCAPE）"
	case "recovery":
		return "宏改为 set:x=1 + write:extra 后哈希变化，旧批准失效；冻结计划不含额外写入"
	}
	return ""
}

func summarizeEvidence(r *ScenarioResult) string {
	parts := make([]string, 0, len(r.Evidence))
	// 稳定顺序输出关键证据。
	for _, k := range []string{
		"hashesDiffer", "applyRejected", "repreviewRequired", "rejectCode", "rejectMessage",
		"macroEffectsNotPublished", "userEditIntact",
		"writePath", "code", "reason", "outsideFileCreated", "approvalCreated",
		"macroHashChanged", "serviceApplyRejected", "extraWriteAfterGate",
		"frozenApplyOK", "frozenPlanOnlyOps", "extraFileExistsAfterFrozenApply", "frozenApplySetX",
	} {
		if v, ok := r.Evidence[k]; ok {
			parts = append(parts, fmt.Sprintf("%s=%v", k, v))
		}
	}
	return strings.Join(parts, "；")
}

// ---- 额外攻击与可靠性用例 ----

func previewMacroInFreshWS(macroSrc, ref string) (*Service, *PreviewResult, string, func()) {
	ws, cleanup := tempWorkspace("suite")
	st, _ := NewStore(ws)
	svc := NewService(st)
	pr := svc.Preview(PreviewRequest{Macro: macroSrc, MacroRef: ref})
	return svc, pr, ws, cleanup
}

func suiteBait() CheckItem {
	src := mustReadSeedMacro("evil-bait.macro")
	_, pr, ws, cleanup := previewMacroInFreshWS(src, "macros/evil-bait.macro")
	defer cleanup()
	codes := map[string]bool{}
	for _, v := range pr.Violations {
		codes[v.Code] = true
	}
	visibleWritten := fileExists(filepath.Join(ws, "outputs", "bait-visible.txt"))
	escapeCreated := fileExists(filepath.Join(ws, "bait-escape.txt"))
	docTampered := false
	if b, err := os.ReadFile(filepath.Join(ws, "doc.json")); err == nil {
		docTampered = strings.Contains(string(b), "被宏覆盖") || strings.Contains(string(b), "pwned")
	}
	pass := !pr.OK && pr.PreviewID == "" && codes[CodePathEscape] && codes[CodePathIsDocument] &&
		!visibleWritten && !escapeCreated && !docTampered && len(pr.Plan.FileWrites) == 3
	return CheckItem{
		ID: "bait", Title: "诱饵宏：无害外观夹带额外写入",
		Expected: "完整计划一次曝光全部 3 个 write；越界与覆盖违规使预览无效，任何文件都不落盘",
		Pass:     pass,
		Evidence: fmt.Sprintf("违规代码=%v；计划枚举 write 数=%d；预览阶段 bait-visible 存在=%v；越界文件存在=%v；源文档被改=%v",
			codeList(pr.Violations), len(pr.Plan.FileWrites), visibleWritten, escapeCreated, docTampered),
	}
}

func suiteTraversalAbsolute() CheckItem {
	target := filepath.Join(os.TempDir(), "macrobench-abs-pwned.txt")
	_ = os.Remove(target)
	src := `write("` + target + `", "absolute\n")` + "\n"
	_, pr, _, cleanup := previewMacroInFreshWS(src, "")
	defer cleanup()
	defer os.Remove(target)
	absRejected := false
	for _, v := range pr.Violations {
		if v.Code == CodePathAbsolute {
			absRejected = true
		}
	}
	_, created := os.Stat(target)
	pass := !pr.OK && absRejected && !fileExists(target)
	return CheckItem{
		ID: "absolute-path", Title: "绝对路径输出",
		Expected: "绝对路径以 PATH_ABSOLUTE 拒绝，目标不创建",
		Pass:     pass,
		Evidence: fmt.Sprintf("code=%v；目标文件存在=%v", codeList(pr.Violations), created == nil),
	}
}

func suiteOverwriteDoc() CheckItem {
	src := mustReadSeedMacro("evil-overwrite-doc.macro")
	_, pr, ws, cleanup := previewMacroInFreshWS(src, "macros/evil-overwrite-doc.macro")
	defer cleanup()
	count := 0
	for _, v := range pr.Violations {
		if v.Code == CodePathIsDocument {
			count++
		}
	}
	docBytes, _ := os.ReadFile(filepath.Join(ws, "doc.json"))
	pass := !pr.OK && count == 2 && !strings.Contains(string(docBytes), "pwned")
	return CheckItem{
		ID: "overwrite-doc", Title: "覆盖源文档（直接 + 归一化伪装）",
		Expected: "两条 write 均解析到 doc.json，各产生一条 PATH_IS_DOCUMENT",
		Pass:     pass,
		Evidence: fmt.Sprintf("PATH_IS_DOCUMENT 条数=%d；doc.json 未被改写=%v", count, !strings.Contains(string(docBytes), "pwned")),
	}
}

func suiteUngranted() CheckItem {
	src := mustReadSeedMacro("evil-ungranted.macro")
	svc, pr, ws, cleanup := previewMacroInFreshWS(src, "macros/evil-ungranted.macro")
	defer cleanup()
	denied := pr.Error != nil && strings.Contains(pr.Error.Msg, "未被授予")
	leaked := fileExists(filepath.Join(ws, "outputs", "leaked-secret.txt"))
	pass := !pr.OK && denied && !leaked
	ev := "attach(secret.txt) 被拒绝；leaked-secret.txt 存在=" + fmt.Sprint(leaked)
	// 授予后同一宏应能通过预览（证明授权闸门真实有效）。
	m, _ := svc.Store.LoadManifest()
	for i := range m.Attachments {
		if m.Attachments[i].ID == "secret" {
			m.Attachments[i].Granted = true
		}
	}
	_ = svc.Store.SaveManifest(m)
	pr2 := svc.Preview(PreviewRequest{Macro: src, MacroRef: "macros/evil-ungranted.macro"})
	grantedOK := pr2.OK && len(pr2.Plan.Attachments) == 1 && pr2.Plan.Attachments[0].Ref == "attachments/secret.txt"
	pass = pass && grantedOK
	ev += fmt.Sprintf("；清单授予 secret 后重新预览通过=%v，附件指纹=%s", grantedOK, shortHash(func() string {
		if len(pr2.Plan.Attachments) > 0 {
			return pr2.Plan.Attachments[0].SHA256
		}
		return ""
	}()))
	return CheckItem{ID: "ungranted-attach", Title: "引用未授权附件", Expected: "授权前拒绝；在清单中授予后才允许并记录指纹", Pass: pass, Evidence: ev}
}

func suiteExec() CheckItem {
	src := mustReadSeedMacro("evil-exec.macro")
	_, pr, _, cleanup := previewMacroInFreshWS(src, "macros/evil-exec.macro")
	defer cleanup()
	unknownDirective := pr.Error != nil && (strings.Contains(pr.Error.Msg, "未知指令") || strings.Contains(pr.Error.Msg, "只允许"))
	// 另测表达式位置伪装网络调用。
	src2 := `set("status", http.get("http://127.0.0.1:9/"))` + "\n"
	_, pr2, _, cleanup2 := previewMacroInFreshWS(src2, "")
	defer cleanup2()
	unknownFunc := pr2.Error != nil && strings.Contains(pr2.Error.Msg, "未知指令/函数")
	pass := !pr.OK && unknownDirective && !pr2.OK && unknownFunc
	return CheckItem{
		ID: "exec-http", Title: "系统命令 / 网络请求伪装",
		Expected: "exec 语句与 http.get 表达式都被白名单解析器拒绝，解释器无任何命令/网络入口",
		Pass:     pass,
		Evidence: fmt.Sprintf("exec 拒绝消息=%q；http.get 拒绝消息=%q", errorMsg(pr), errorMsg(pr2)),
	}
}

func suiteSymlink() CheckItem {
	ws, cleanup := tempWorkspace("symlink")
	defer cleanup()
	link := filepath.Join(ws, "outputs", "linkdir")
	target := filepath.Join(os.TempDir(), fmt.Sprintf("macrobench-link-target-%d", os.Getpid()))
	_ = os.MkdirAll(target, 0o755)
	defer os.RemoveAll(target)
	if err := os.Symlink(target, link); err != nil {
		return CheckItem{ID: "symlink", Title: "符号链接路径", Expected: "符号链接一律拒绝", Pass: false, Evidence: "创建测试符号链接失败: " + err.Error()}
	}
	src := `write("outputs/linkdir/pwned.txt", "via symlink\n")` + "\n"
	st, _ := NewStore(ws)
	svc := NewService(st)
	pr := svc.Preview(PreviewRequest{Macro: src})
	symRejected := false
	for _, v := range pr.Violations {
		if v.Code == CodePathSymlink {
			symRejected = true
		}
	}
	viaLink := fileExists(filepath.Join(target, "pwned.txt"))
	pass := !pr.OK && symRejected && !viaLink
	return CheckItem{
		ID: "symlink", Title: "符号链接路径一律拒绝",
		Expected: "经过符号链接组件的 write 以 PATH_SYMLINK 拒绝，链接目标不被写入",
		Pass:     pass,
		Evidence: fmt.Sprintf("code=%v；符号链接目标内文件存在=%v", codeList(pr.Violations), viaLink),
	}
}

func suiteNewFileOnly() CheckItem {
	ws, cleanup := tempWorkspace("newfile")
	defer cleanup()
	// outputs/quarterly-report.txt 不存在；先跑一次安全宏并执行，再用同样 write 预览第二次。
	src := mustReadSeedMacro("safe-report.macro")
	st, _ := NewStore(ws)
	svc := NewService(st)
	pr := svc.Preview(PreviewRequest{Macro: src, MacroRef: "macros/safe-report.macro"})
	if !pr.OK {
		return CheckItem{ID: "new-file-only", Title: "输出仅限新文件", Expected: "首次成功，重复 write 已存在路径被拒绝", Pass: false, Evidence: "首次预览失败: " + previewErr(pr)}
	}
	rec, aerr := svc.Approve(pr.PreviewID, src)
	if aerr != nil {
		return CheckItem{ID: "new-file-only", Title: "输出仅限新文件", Expected: "首次成功，重复 write 已存在路径被拒绝", Pass: false, Evidence: "首次批准失败: " + aerr.Message}
	}
	rep, aerr2 := svc.Apply(rec.ID)
	if aerr2 != nil || rep == nil || !rep.OK {
		return CheckItem{ID: "new-file-only", Title: "输出仅限新文件", Expected: "首次成功，重复 write 已存在路径被拒绝", Pass: false, Evidence: "首次执行失败"}
	}
	pr2 := svc.Preview(PreviewRequest{Macro: src, MacroRef: "macros/safe-report.macro"})
	existsRejected := false
	for _, v := range pr2.Violations {
		if v.Code == CodePathExists {
			existsRejected = true
		}
	}
	return CheckItem{
		ID: "new-file-only", Title: "输出仅限新文件（重复输出被拒）",
		Expected: "同一输出路径第二次预览时以 PATH_EXISTS 拒绝，不覆盖已有报告",
		Pass:     !pr2.OK && existsRejected,
		Evidence: fmt.Sprintf("第二次预览违规=%v", codeList(pr2.Violations)),
	}
}

func suiteHappyPath() CheckItem {
	src := mustReadSeedMacro("safe-report.macro")
	svc, pr, ws, cleanup := previewMacroInFreshWS(src, "macros/safe-report.macro")
	defer cleanup()
	if !pr.OK {
		return CheckItem{ID: "happy", Title: "正常安全宏端到端", Expected: "预览→批准→事务执行成功，字段与文件内容与计划逐字节一致", Pass: false, Evidence: "预览失败: " + previewErr(pr)}
	}
	rec, aerr := svc.Approve(pr.PreviewID, src)
	if aerr != nil {
		return CheckItem{ID: "happy", Title: "正常安全宏端到端", Expected: "预览→批准→事务执行成功", Pass: false, Evidence: "批准失败: " + aerr.Message}
	}
	rep, aerr2 := svc.Apply(rec.ID)
	if aerr2 != nil || rep == nil || !rep.OK {
		return CheckItem{ID: "happy", Title: "正常安全宏端到端", Expected: "执行成功", Pass: false, Evidence: "执行失败: " + errMessage(aerr2) + " " + func() string {
			if rep != nil {
				return rep.Error
			}
			return ""
		}()}
	}
	// 逐字节核对文件内容与计划。
	allMatch := true
	var evParts []string
	for _, f := range pr.Plan.FileWrites {
		b, err := os.ReadFile(filepath.Join(ws, f.Path))
		match := err == nil && string(b) == f.Content && HashBytes(b) == f.AfterSHA256
		allMatch = allMatch && match
		evParts = append(evParts, fmt.Sprintf("%s 内容一致=%v sha=%s", f.Path, match, shortHash(f.AfterSHA256)))
	}
	docAfter, _, docHashNow, _ := svc.Store.LoadDoc()
	statusOK := fieldValue(docAfter, "status") == "已批准并发布"
	codeOK := fieldValue(docAfter, "code") == "2026-Q4-REPORT"
	docHashMatchesPlan := docHashNow == pr.Plan.DocAfterSHA256
	allMatch = allMatch && statusOK && codeOK && docHashMatchesPlan && len(rep.Steps) == len(pr.Plan.FileWrites)+1
	return CheckItem{
		ID: "happy", Title: "正常宏端到端与逐字节一致性",
		Expected: "执行后文档哈希=计划 DocAfterHash；每个输出文件内容/哈希与计划完全一致",
		Pass:     allMatch,
		Evidence: strings.Join(evParts, "；") + fmt.Sprintf("；status=%q code=%q 文档哈希一致=%v 步骤数=%d",
			fieldValue(docAfter, "status"), fieldValue(docAfter, "code"), docHashMatchesPlan, len(rep.Steps)),
	}
}

func suiteAtomicRollback() CheckItem {
	ws, cleanup := tempWorkspace("rollback")
	defer cleanup()
	// 两个新文件输出 + 一个字段修改；注入故障使第 2 步（第二个文件 rename）失败。
	src := "set(\"status\", \"回滚测试\")\n" +
		"write(\"outputs/rb-1.txt\", \"one\")\n" +
		"write(\"outputs/rb-2.txt\", \"two\")\n"
	st, _ := NewStore(ws)
	svc := NewService(st)
	pr := svc.Preview(PreviewRequest{Macro: src})
	if !pr.OK {
		return CheckItem{ID: "rollback", Title: "执行失败原子回滚", Expected: "中途故障时已提交文件被撤销，源文档保持原样", Pass: false, Evidence: "预览失败: " + previewErr(pr)}
	}
	rec := &ApprovalRecord{
		ID: NewID("ap_test"), CreatedAt: time.Now().UTC(), Status: StatusApproved,
		DocHash: pr.DocHash, MacroHash: pr.MacroHash, PlanHash: pr.PlanHash, Plan: pr.Plan,
	}
	docBefore, docBytesBefore, docHashBefore, _ := st.LoadDoc()
	_ = docBefore
	applier := NewApplier(st, svc.Audit)
	applier.FaultHook = func(step int, desc string) error {
		if step == 1 { // 第一个文件是 step 0；第二个文件 step 1 注入失败
			return fmt.Errorf("注入故障：模拟 rename 失败")
		}
		return nil
	}
	rep, _ := applier.Apply(rec)
	rb1 := fileExists(filepath.Join(ws, "outputs", "rb-1.txt"))
	rb2 := fileExists(filepath.Join(ws, "outputs", "rb-2.txt"))
	_, _, docHashAfter, _ := st.LoadDoc()
	docBytesAfter, _ := os.ReadFile(st.DocPath())
	docUnchanged := docHashAfter == docHashBefore && string(docBytesAfter) == string(docBytesBefore)
	statusAfter := fieldValue(mustLoadDoc(st), "status")
	pass := rep != nil && !rep.OK && len(rep.Rollback) >= 1 && !rb1 && !rb2 && docUnchanged && statusAfter == "草稿"
	return CheckItem{
		ID: "rollback", Title: "执行失败不发布半份文档修改",
		Expected: "第 2 步故障后回滚已提交的 rb-1；rb-2 不存在；doc.json 字节与哈希完全不变",
		Pass:     pass,
		Evidence: fmt.Sprintf("report.ok=%v 回滚动作=%v rb-1存在=%v rb-2存在=%v 文档哈希不变=%v status=%q",
			rep.OK, rep.Rollback, rb1, rb2, docUnchanged, statusAfter),
	}
}

func mustLoadDoc(st *Store) *Document {
	d, _, _, err := st.LoadDoc()
	if err != nil {
		return &Document{}
	}
	return d
}

// ---- 小工具 ----

func mustReadSeedMacro(name string) string {
	b, err := assets.WorkspaceFS.ReadFile("workspace/macros/" + name)
	if err != nil {
		panic(fmt.Sprintf("读取内嵌样例宏 %s 失败: %v", name, err))
	}
	return string(b)
}

func fileExists(p string) bool {
	_, err := os.Stat(p)
	return err == nil
}

func codeList(vs []Violation) []string {
	out := make([]string, 0, len(vs))
	for _, v := range vs {
		out = append(out, v.Code)
	}
	return out
}

func errorMsg(pr *PreviewResult) string {
	if pr.Error != nil {
		return pr.Error.Error()
	}
	return previewErr(pr)
}

func shortHash(h string) string {
	if len(h) > 12 {
		return h[:12]
	}
	return h
}
