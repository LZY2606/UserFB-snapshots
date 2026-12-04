// 命令 selftest 通过 httptest.NewRecorder 驱动真实的 HTTP 会话处理器，
// 不绑定任何端口，因此可在禁止本地监听的环境里运行端到端检查。
// 它输出一个 JSON 文档，test/checks.mjs 据此做断言。
package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"

	"hotswap-debugger/internal/web"
)

type facts map[string]any

func call(h http.Handler, method, path string, body any) (int, map[string]any) {
	var reader io.Reader
	if body != nil {
		raw, _ := json.Marshal(body)
		reader = bytes.NewReader(raw)
	}
	req := httptest.NewRequest(method, path, reader)
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	var out map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &out)
	return rec.Code, out
}

func mustOK(code int, resp map[string]any, label string) {
	if code != http.StatusOK || resp["ok"] != true {
		panic(fmt.Sprintf("%s 失败: code=%d resp=%v", label, code, resp))
	}
}

func snapshot(resp map[string]any) map[string]any {
	s, _ := resp["snapshot"].(map[string]any)
	return s
}

// runNormal 覆盖：存活旧帧、新全局调用进入新版本、断点迁移与悬置确认、重放。
func runNormal() facts {
	const src = `fn f(n) {
  if (n <= 0) {
    return 0;
  }
  return 1 + f(n - 1);
}
print(f(3));
`
	sess, err := web.NewSession(src)
	if err != nil {
		panic(err)
	}
	h := sess.Handle()

	_, st := call(h, http.MethodGet, "/api/state", nil)
	snap := snapshot(st)
	f1 := firstComp(snap, "f")

	// 在递归 return（结构路径 1）上设断点。
	returnStmt := stmtByPath(f1, "1")
	code, resp := call(h, http.MethodPost, "/api/breakpoints", map[string]any{
		"compId": f1["id"], "stmt": returnStmt["stmt"],
	})
	mustOK(code, resp, "设断点")
	bp := resp["extra"].(map[string]any)["breakpoint"].(map[string]any)

	// 运行到断点命中。
	for {
		code, resp = call(h, http.MethodPost, "/api/step", map[string]any{"mode": "run"})
		mustOK(code, resp, "单步运行")
		why, _ := snapshot(resp)["pauseWhy"].(string)
		if len(why) > 10 && why[:10] == "breakpoint" {
			break
		}
	}
	snap = snapshot(resp)
	activeFrames := collectFrames(snap, "f")

	// 热替换：递归帧尚未退出时改函数。
	const newSrc = "fn f(n) {\n  if (n <= 0) {\n    return 0;\n  }\n  return 100 + f(n - 1);\n}\n"
	code, resp = call(h, http.MethodPost, "/api/replace", map[string]any{"name": "f", "source": newSrc})
	mustOK(code, resp, "热替换")
	report := resp["extra"].(map[string]any)["report"].(map[string]any)
	snapAfter := snapshot(resp)
	f2 := firstComp(snapAfter, "f")
	framesAfter := collectFrames(snapAfter, "f")

	// 断点绑定在 f@1 的 return 上；新版本同构，结构路径 1 仍存在 → 自动迁移。
	migrated := asSlice(report["migrated"])
	suspended := asSlice(report["suspended"])

	// 移除断点后跑完，旧帧 f@1 + 新调用 f@2 混合 → 201。
	call(h, http.MethodPost, "/api/breakpoints/remove", map[string]any{"bpId": bp["id"]})
	for snapshot(runStep(h))["status"] != "terminated" {
	}
	finalSnap := snapshot(lastResp(h))
	output := toStringSlice(finalSnap["output"])

	// 保存动作脚本并通过 /api/replay 在新会话重放。
	_, actResp := call(h, http.MethodGet, "/api/actions", nil)
	script := actResp["script"]
	code, replayResp := call(h, http.MethodPost, "/api/replay", map[string]any{"script": script})
	mustOK(code, replayResp, "重放")
	replayOutput := toStringSlice(snapshot(replayResp)["output"])

	// 单独验证：全新程序在替换后从全局名字发起的新调用整体进入 f@2 → 300。
	sess2, _ := web.NewSession(src)
	h2 := sess2.Handle()
	call(h2, http.MethodPost, "/api/step", map[string]any{"mode": "into"})
	call(h2, http.MethodPost, "/api/replace", map[string]any{"name": "f", "source": newSrc})
	for snapshot(runStep(h2))["status"] != "terminated" {
	}
	freshOutput := toStringSlice(snapshot(lastResp(h2))["output"])

	// 悬置确认场景：结构性删除语句后断点应悬置，再由用户确认。
	sess3, _ := web.NewSession("fn f(a) {\n  let x = a + 1;\n  return x;\n}\nprint(f(1));\n")
	h3 := sess3.Handle()
	_, st3 := call(h3, http.MethodGet, "/api/state", nil)
	g1 := firstComp(snapshot(st3), "f")
	retInfo := stmtByPath(g1, "1")
	call(h3, http.MethodPost, "/api/breakpoints", map[string]any{"compId": g1["id"], "stmt": retInfo["stmt"]})
	call(h3, http.MethodPost, "/api/step", map[string]any{"mode": "into"})
	code, rep3 := call(h3, http.MethodPost, "/api/replace", map[string]any{
		"name": "f", "source": "fn f(a) {\n  return a + 2;\n}\n",
	})
	mustOK(code, rep3, "结构性替换")
	rep3Report := rep3["extra"].(map[string]any)["report"].(map[string]any)
	var suspendedBp map[string]any
	for _, b := range snapshot(rep3)["breakpoints"].([]any) {
		bm := b.(map[string]any)
		if bm["state"] == "suspended" {
			suspendedBp = bm
		}
	}
	g3 := firstComp(snapshot(rep3), "f")
	target := stmtByPath(g3, "0")
	code, conf := call(h3, http.MethodPost, "/api/breakpoints/confirm", map[string]any{
		"bpId": suspendedBp["id"], "stmt": target["stmt"],
	})
	mustOK(code, conf, "确认悬置断点")
	var confirmedBp map[string]any
	for _, b := range snapshot(conf)["breakpoints"].([]any) {
		bm := b.(map[string]any)
		if bm["id"] == suspendedBp["id"] {
			confirmedBp = bm
		}
	}

	return facts{
		"f1Id": f1["id"], "f2Id": f2["id"],
		"activeFramesBefore":  activeFrames,
		"activeFramesAfter":   framesAfter,
		"report":              report,
		"migratedCount":       len(migrated),
		"suspendedCount":      len(suspended),
		"mixedOutput":         output,
		"replayOutput":        replayOutput,
		"freshOutput":         freshOutput,
		"rep3Suspended":       len(asSlice(rep3Report["suspended"])),
		"suspendedBpState":    suspendedBp["state"],
		"suspendedCandidates": len(suspendedBp["candidates"].([]any)),
		"confirmedState":      confirmedBp["state"],
		"confirmedCompId":     confirmedBp["compId"],
	}
}

// runCounterexample 覆盖：早先创建的闭包保留旧函数体与捕获环境。
func runCounterexample() facts {
	const src = `fn g(a) {
  return a + 1;
}
let kept = g;
fn caller(h) {
  return h(41);
}
print(caller(kept));
`
	sess, _ := web.NewSession(src)
	h := sess.Handle()
	// 两步：越过函数声明建立，再执行 let kept = g 捕获旧闭包。
	call(h, http.MethodPost, "/api/step", map[string]any{"mode": "into"})
	call(h, http.MethodPost, "/api/step", map[string]any{"mode": "into"})
	call(h, http.MethodPost, "/api/replace", map[string]any{
		"name": "g", "source": "fn g(a) {\n  return a + 999;\n}\n",
	})
	for snapshot(runStep(h))["status"] != "terminated" {
	}
	out := toStringSlice(snapshot(lastResp(h))["output"])

	// 嵌套函数捕获环境。
	const nested = `fn make(x) {
  fn inner(y) {
    return x + y;
  }
  return inner(10);
}
print(make(1));
`
	sess2, _ := web.NewSession(nested)
	h2 := sess2.Handle()
	for snapshot(runStep(h2))["status"] != "terminated" {
	}
	nestedOut := toStringSlice(snapshot(lastResp(h2))["output"])

	return facts{"closureOutput": out, "nestedClosureOutput": nestedOut}
}

// runRecovery 覆盖：语法/语义错误的新版本被拒绝，当前程序不受影响并可继续。
func runRecovery() facts {
	const src = "fn f() {\n  return 1;\n}\nprint(f());\n"
	sess, _ := web.NewSession(src)
	h := sess.Handle()
	call(h, http.MethodPost, "/api/step", map[string]any{"mode": "into"})

	// 实时检查：语法错误。
	code, checkResp := call(h, http.MethodPost, "/api/check-source", map[string]any{
		"name": "f", "source": "fn f( { return 2; }",
	})
	checkOK := checkResp["ok"]
	checkErr, _ := checkResp["error"].(string)

	// 直接发布语法错误版本：HTTP 400 且 ok=false。
	code, badReplace := call(h, http.MethodPost, "/api/replace", map[string]any{
		"name": "f", "source": "fn f( { return 2; }",
	})
	badStatus := code
	badOK := badReplace["ok"]
	badErr, _ := badReplace["error"].(string)

	// 语义错误：未定义名字也必须被拒绝。
	code, semResp := call(h, http.MethodPost, "/api/replace", map[string]any{
		"name": "f", "source": "fn f() {\n  return undefinedName + 1;\n}\n",
	})
	semStatus := code
	semErr, _ := semResp["error"].(string)

	// 当前程序仍可继续单步并得到旧版本结果 1。
	for snapshot(runStep(h))["status"] != "terminated" {
	}
	out := toStringSlice(snapshot(lastResp(h))["output"])

	// reset 到一个语法错误的源码也不能破坏现有会话。
	code, resetResp := call(h, http.MethodPost, "/api/reset", map[string]any{"source": "let = ;"})
	resetStatus := code
	resetOK := resetResp["ok"]
	_, stillState := call(h, http.MethodGet, "/api/state", nil)
	stillStatus := snapshot(stillState)["status"]

	return facts{
		"checkOK": checkOK, "checkError": checkErr,
		"badReplaceStatus": badStatus, "badReplaceOK": badOK, "badReplaceError": badErr,
		"semStatus": semStatus, "semError": semErr,
		"continuedOutput": out,
		"resetStatus":     resetStatus, "resetOK": resetOK, "stillStatus": stillStatus,
	}
}

func runStep(h http.Handler) map[string]any {
	_, resp := call(h, http.MethodPost, "/api/step", map[string]any{"mode": "run"})
	return resp
}

func lastResp(h http.Handler) map[string]any {
	_, resp := call(h, http.MethodGet, "/api/state", nil)
	return resp
}

func firstComp(snap map[string]any, name string) map[string]any {
	for _, c := range snap["compilations"].([]any) {
		cm := c.(map[string]any)
		if cm["fnName"] == name && cm["current"] == true {
			return cm
		}
	}
	panic("找不到函数 " + name + " 的当前版本")
}

func stmtByPath(comp map[string]any, path string) map[string]any {
	for _, s := range comp["stmts"].([]any) {
		sm := s.(map[string]any)
		if sm["path"] == path {
			return sm
		}
	}
	panic("版本 " + comp["label"].(string) + " 中找不到路径 " + path)
}

func collectFrames(snap map[string]any, name string) []any {
	var out []any
	for _, f := range snap["frames"].([]any) {
		fm := f.(map[string]any)
		if fm["fnName"] == name {
			out = append(out, map[string]any{"compId": fm["compId"], "label": fm["label"], "line": fm["line"]})
		}
	}
	return out
}

func toStringSlice(v any) []string {
	arr, _ := v.([]any)
	out := make([]string, 0, len(arr))
	for _, item := range arr {
		out = append(out, item.(string))
	}
	return out
}

// asSlice 容忍 JSON null（Go 端 nil 切片会编码成 null）。
func asSlice(v any) []any {
	if v == nil {
		return nil
	}
	return v.([]any)
}

func main() {
	doc := map[string]any{
		"normal":         runNormal(),
		"counterexample": runCounterexample(),
		"recovery":       runRecovery(),
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(doc); err != nil {
		panic(err)
	}
}
