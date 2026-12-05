// Command sheetcli drives the workbook engine without a browser. It is used by
// the Go tests and by the JavaScript application checks.
package main

import (
	"bufio"
	"encoding/json"
	"fmt"
	"os"
	"strings"

	"spreadsheet/internal/sheet"
)

type request struct {
	Cmd    string            `json:"cmd"`
	Addr   string            `json:"addr"`
	From   string            `json:"from"`
	Text   string            `json:"text"`
	To     string            `json:"to"`
	Inputs map[string]string `json:"inputs"`
}

func main() {
	e := sheet.New(64, 64)
	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 1024), 1024*1024)
	enc := json.NewEncoder(os.Stdout)
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if line == "" {
			continue
		}
		var req request
		if err := json.Unmarshal([]byte(line), &req); err != nil {
			_ = enc.Encode(map[string]any{"error": "bad request: " + err.Error()})
			continue
		}
		var reply any
		switch req.Cmd {
		case "set":
			out := e.SetCell(req.Addr, req.Text)
			reply = map[string]any{"outcome": out, "state": e.State()}
		case "clear":
			out := e.ClearCell(req.Addr)
			reply = map[string]any{"outcome": out, "state": e.State()}
		case "move":
			out := e.MoveCell(req.From, req.To)
			reply = map[string]any{"outcome": out, "state": e.State()}
		case "undo":
			out := e.Undo()
			reply = map[string]any{"outcome": out, "state": e.State()}
		case "redo":
			out := e.Redo()
			reply = map[string]any{"outcome": out, "state": e.State()}
		case "load":
			if err := e.LoadInputs(req.Inputs); err != nil {
				reply = map[string]any{"error": err.Error(), "state": e.State()}
			} else {
				reply = map[string]any{"state": e.State()}
			}
		case "cell":
			v, err := e.Cell(req.Addr)
			if err != nil {
				reply = map[string]any{"error": err.Error()}
			} else {
				reply = map[string]any{"cell": v}
			}
		case "state":
			reply = map[string]any{"state": e.State()}
		case "export":
			reply = map[string]any{"inputs": e.ExportInputs()}
		default:
			reply = map[string]any{"error": fmt.Sprintf("unknown command %q", req.Cmd)}
		}
		if err := enc.Encode(reply); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
	}
	if err := scanner.Err(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
