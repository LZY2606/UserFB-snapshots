package main

import (
	"encoding/json"
	"fmt"
	"io"
	"os"
	"strings"

	"fingrid/internal/engine"
	"fingrid/internal/workbook"
)

// sheetcli executes a JSON array of commands against the real engine.
// It exists so the browser-free checks exercise identical code to the UI.
//
// Input:  [{"op":"edit","cell":"A1","text":"=SEQ(2,2,1)"}, ...]
// Ops:    edit, clear, move(from,to), undo, redo, reset (empty book),
// load-sample, seed (workbook-file write)
// Output: {"ok":bool,"message":..,"results":[...],"state":{...view...}}

type command struct {
	Op   string `json:"op"`
	Cell string `json:"cell"`
	From string `json:"from"`
	To   string `json:"to"`
	Text string `json:"text"`
}

type result struct {
	OK      bool   `json:"ok"`
	Message string `json:"message,omitempty"`
	Label   string `json:"label,omitempty"`
}

type output struct {
	OK      bool         `json:"ok"`
	Message string       `json:"message,omitempty"`
	Results []result     `json:"results"`
	State   *engine.View `json:"state,omitempty"`
}

func fail(out *output, msg string) result {
	out.OK = false
	return result{Message: msg}
}

func run(cmds []command) output {
	sess := engine.NewSession()
	// The bundled sample is preloaded; "reset" returns to the empty book and
	// "load-sample" reapplies the sample, so checks can pick their base.
	if err := workbook.LoadSample(sess); err != nil {
		fmt.Fprintf(os.Stderr, "warning: sample load failed: %v\n", err)
	}
	out := output{OK: true}
	for _, cmd := range cmds {
		var r result
		switch cmd.Op {
		case "edit":
			c, err := engine.ParseCoord(cmd.Cell)
			if err != nil {
				r = fail(&out, "无效单元格："+cmd.Cell)
				break
			}
			er := sess.Edit(c, cmd.Text)
			r = result{OK: er.OK, Message: er.Message, Label: er.Label}
			if !er.OK {
				out.OK = false
			}
		case "clear":
			c, err := engine.ParseCoord(cmd.Cell)
			if err != nil {
				r = fail(&out, "无效单元格："+cmd.Cell)
				break
			}
			er := sess.ClearCell(c)
			r = result{OK: er.OK, Message: er.Message, Label: er.Label}
			if !er.OK {
				out.OK = false
			}
		case "move":
			from, err1 := engine.ParseCoord(cmd.From)
			to, err2 := engine.ParseCoord(cmd.To)
			if err1 != nil || err2 != nil {
				r = fail(&out, "无效移动地址")
				break
			}
			er := sess.Move(from, to)
			r = result{OK: er.OK, Message: er.Message, Label: er.Label}
			if !er.OK {
				out.OK = false
			}
		case "undo":
			er := sess.Undo()
			r = result{OK: er.OK, Message: er.Message, Label: er.Label}
			if !er.OK {
				out.OK = false
			}
		case "redo":
			er := sess.Redo()
			r = result{OK: er.OK, Message: er.Message, Label: er.Label}
			if !er.OK {
				out.OK = false
			}
		case "reset":
			// Deterministic empty base for checks and scripted runs.
			sess.Reset()
			r = result{OK: true, Label: "清空工作簿"}
		case "load-sample":
			sess.Reset()
			if err := workbook.LoadSample(sess); err != nil {
				r = fail(&out, err.Error())
			} else {
				r = result{OK: true, Label: "加载样例"}
			}
		case "seed":
			// Workbook-file write: bypasses the interactive result-cell
			// guard so stored layouts can reproduce blocking states.
			c, err := engine.ParseCoord(cmd.Cell)
			if err != nil {
				r = fail(&out, "无效单元格："+cmd.Cell)
				break
			}
			er := sess.Seed(c, cmd.Text)
			r = result{OK: er.OK, Message: er.Message, Label: er.Label}
			if !er.OK {
				out.OK = false
			}
		default:
			r = fail(&out, "未知操作："+cmd.Op)
		}
		out.Results = append(out.Results, r)
	}
	out.State = sess.View()
	return out
}

func main() {
	raw, err := io.ReadAll(os.Stdin)
	if err != nil {
		fmt.Fprintf(os.Stderr, "读取输入失败：%v\n", err)
		os.Exit(2)
	}
	var cmds []command
	trimmed := strings.TrimSpace(string(raw))
	if trimmed == "" {
		cmds = nil
	} else if err := json.Unmarshal([]byte(trimmed), &cmds); err != nil {
		fmt.Fprintf(os.Stderr, "命令 JSON 无效：%v\n", err)
		os.Exit(2)
	}
	out := run(cmds)
	enc := json.NewEncoder(os.Stdout)
	enc.SetEscapeHTML(false)
	if err := enc.Encode(out); err != nil {
		fmt.Fprintf(os.Stderr, "写出结果失败：%v\n", err)
		os.Exit(2)
	}
}
