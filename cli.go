package main

import (
	"encoding/json"
	"fmt"
	"io"
	"os"
)

// cliEnvelope 是 `hierlogic check <cmd>` 的统一请求体。
type cliEnvelope struct {
	Project    *Project        `json:"project"`
	ModuleID   string          `json:"moduleId"`
	InstanceID string          `json:"instanceId"`
	VersionID  string          `json:"versionId"`
	A          string          `json:"a"`
	B          string          `json:"b"`
	Note       string          `json:"note"`
	Inputs     map[string]int  `json:"inputs"`
}

type cliResponse map[string]any

// runCLI 处理无端口的 JSON 命令行接口，被 test/checks.mjs 与手工脚本使用。
// 协议：hierlogic check <seed|compare|switch|commit|evaluate|validate>，请求 JSON 从 stdin 读，结果 JSON 写 stdout。
func runCLI(args []string) int {
	if len(args) == 0 {
		fmt.Fprintln(os.Stderr, "usage: hierlogic check <seed|compare|switch|commit|evaluate|validate>")
		return 2
	}
	cmd := args[0]
	raw, err := io.ReadAll(os.Stdin)
	if err != nil {
		writeCLI(cliResponse{"ok": false, "error": "read stdin: " + err.Error()})
		return 2
	}
	req := cliEnvelope{}
	if len(raw) > 0 {
		if err := json.Unmarshal(raw, &req); err != nil {
			writeCLI(cliResponse{"ok": false, "error": "bad json: " + err.Error()})
			return 2
		}
	}

	switch cmd {
	case "seed":
		writeCLI(cliResponse{"ok": true, "project": SeedProject()})
		return 0

	case "compare":
		res, issues := CompareVersions(req.Project, req.ModuleID, req.A, req.B)
		if len(issues) > 0 {
			writeCLI(cliResponse{"ok": false, "issues": issues})
			return 0
		}
		writeCLI(cliResponse{"ok": true, "result": res})
		return 0

	case "switch":
		out, issues := ApplySwitch(SwitchRequest{
			Project:    req.Project,
			ModuleID:   req.ModuleID,
			InstanceID: req.InstanceID,
			VersionID:  req.VersionID,
		})
		resp := cliResponse{"ok": len(issues) == 0}
		if len(issues) > 0 {
			resp["issues"] = issues
			// 失败时回显未改动的原始文档，便于调用方断言“整次提交未发生”。
			resp["project"] = req.Project
		} else {
			resp["project"] = out
		}
		writeCLI(resp)
		return 0

	case "commit":
		out, issues := CommitDraft(req.Project, req.ModuleID, req.Note)
		resp := cliResponse{"ok": len(issues) == 0}
		if len(issues) > 0 {
			resp["issues"] = issues
			resp["project"] = req.Project
		} else {
			resp["project"] = out
		}
		writeCLI(resp)
		return 0

	case "evaluate":
		out, err := Evaluate(req.Project, req.ModuleID, req.VersionID, req.Inputs)
		if err != nil {
			writeCLI(cliResponse{"ok": false, "error": err.Error()})
			return 0
		}
		writeCLI(cliResponse{"ok": true, "outputs": out.Outputs, "cones": out.Cones})
		return 0

	case "validate":
		if req.Project == nil {
			writeCLI(cliResponse{"ok": false, "error": "missing project"})
			return 2
		}
		mid := req.ModuleID
		if mid == "" {
			mid = req.Project.RootModuleID
		}
		mod := req.Project.Modules[mid]
		if mod == nil {
			writeCLI(cliResponse{"ok": false, "issues": []Issue{issuef("unknown_module", "模块不存在: "+mid)}})
			return 0
		}
		issues := ValidateClosure(req.Project, mid, DraftID, &mod.Draft)
		writeCLI(cliResponse{"ok": len(issues) == 0, "issues": issues})
		return 0

	default:
		writeCLI(cliResponse{"ok": false, "error": "unknown check command: " + cmd})
		return 2
	}
}

func writeCLI(v any) {
	enc := json.NewEncoder(os.Stdout)
	enc.SetEscapeHTML(false)
	if err := enc.Encode(v); err != nil {
		fmt.Fprintln(os.Stderr, "encode response: "+err.Error())
	}
}
