// Command harness drives the real notebook engine over stdin/stdout as
// newline-delimited JSON. It exists so test/checks.mjs can assert against the
// actual Go implementation without opening a TCP port (sandboxes often refuse
// local binding). Each request is one line:
//
//	{"op":"add","id":"a","name":"A","expr":"1","delay":"0"}
//	{"op":"setExpr","id":"a","expr":"5"}
//	{"op":"run","target":"b"} {"op":"cancel","target":"b"}
//	{"op":"release","bucket":"250"} {"op":"save","path":"..."}
//	{"op":"load","path":"..."} {"op":"state"} {"op":"end"}
//
// Every line produces one JSON response; the response always has an "op"
// field and either "ok":true with state, or "ok":false with an error.
package main

import (
	"bufio"
	"encoding/json"
	"fmt"
	"os"
	"strings"

	"notebook/internal/notebook"
)

type request struct {
	Op     string `json:"op"`
	ID     string `json:"id"`
	Name   string `json:"name"`
	Expr   string `json:"expr"`
	Delay  string `json:"delay"`
	Target string `json:"target"`
	Bucket string `json:"bucket"`
	Path   string `json:"path"`
	Index  *int   `json:"index"`
}

func main() {
	e := notebook.NewEngine()
	if len(os.Args) > 1 {
		if err := e.Load(os.Args[1]); err != nil {
			fmt.Fprintln(os.Stderr, "load:", err)
			os.Exit(1)
		}
	}
	in := bufio.NewScanner(os.Stdin)
	in.Buffer(make([]byte, 1<<20), 1<<20)
	out := json.NewEncoder(os.Stdout)
	for in.Scan() {
		line := strings.TrimSpace(in.Text())
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		var req request
		if err := json.Unmarshal([]byte(line), &req); err != nil {
			_ = out.Encode(map[string]any{"op": "parse", "ok": false, "error": err.Error()})
			continue
		}
		resp := map[string]any{"op": req.Op, "ok": true}
		switch req.Op {
		case "end":
			resp["state"] = e.State()
			_ = out.Encode(resp)
			return
		case "state":
		case "add":
			c, err := e.AddCell(req.ID, req.Name, req.Expr, req.Delay)
			if err != nil {
				resp["ok"] = false
				resp["error"] = err.Error()
			} else {
				resp["id"] = c.ID
			}
		case "setName", "setExpr", "setDelay", "move", "remove":
			var err error
			switch req.Op {
			case "setName":
				err = e.SetName(req.ID, req.Name)
			case "setExpr":
				err = e.SetExpr(req.ID, req.Expr)
			case "setDelay":
				err = e.SetDelay(req.ID, req.Delay)
			case "move":
				if req.Index == nil {
					err = fmt.Errorf("index required")
				} else {
					err = e.Move(req.ID, *req.Index)
				}
			case "remove":
				err = e.RemoveCell(req.ID)
			}
			if err != nil {
				resp["ok"] = false
				resp["error"] = err.Error()
			}
		case "run":
			r, runErr := e.Run(req.Target)
			if runErr != nil {
				resp["ok"] = false
				resp["error"] = runErr
			} else {
				resp["run"] = r
			}
		case "cancel":
			r, err := e.Cancel(req.Target)
			if err != nil {
				resp["ok"] = false
				resp["error"] = err.Error()
			} else {
				resp["cancel"] = r
			}
		case "release":
			r, err := e.Release(req.Bucket)
			if err != nil {
				resp["ok"] = false
				resp["error"] = err.Error()
			} else {
				resp["release"] = r
			}
		case "save":
			err := e.Save(req.Path)
			if err != nil {
				resp["ok"] = false
				resp["error"] = err.Error()
			}
		case "load":
			err := e.Load(req.Path)
			if err != nil {
				resp["ok"] = false
				resp["error"] = err.Error()
			}
		case "reset":
			e.Reset()
		default:
			resp["ok"] = false
			resp["error"] = "unknown op " + req.Op
		}
		resp["state"] = e.State()
		_ = out.Encode(resp)
	}
}
