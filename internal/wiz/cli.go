package wiz

import (
	"bufio"
	"encoding/json"
	"fmt"
	"os"
	"sync"
)

// CLIRequest is one line-delimited JSON command on stdin.
type CLIRequest struct {
	ID     string `json:"id"`
	Cmd    string `json:"cmd"`
	RunID  string `json:"runId,omitempty"`
	StepID string `json:"stepId,omitempty"`

	Mode               string `json:"mode,omitempty"`
	Scenario           string `json:"scenario,omitempty"`
	Seed               bool   `json:"seed,omitempty"`
	FailStepID         string `json:"failStepId,omitempty"`
	CrashAfterStep     string `json:"crashAfterStep,omitempty"`
	InterruptAfterStep string `json:"interruptAfterStep,omitempty"`

	Action   string `json:"action,omitempty"`
	SeedKind string `json:"seedKind,omitempty"`
	RelPath  string `json:"relPath,omitempty"`
	Content  string `json:"content,omitempty"`
	Limit    int    `json:"limit,omitempty"`
}

// CLIResponse is one JSON line on stdout.
type CLIResponse struct {
	ID    string `json:"id"`
	OK    bool   `json:"ok"`
	Data  any    `json:"data,omitempty"`
	Error string `json:"error,omitempty"`
}

// RunCLI serves the line protocol until stdin closes or a shutdown command.
// It drives the exact same Engine as the HTTP server and browser UI.
func RunCLI(cfg Config) int {
	eng, err := NewEngine(cfg)
	if err != nil {
		fmt.Fprintf(os.Stderr, "engine init failed: %v\n", err)
		return 2
	}
	var writeMu sync.Mutex
	write := func(resp CLIResponse) {
		line, _ := json.Marshal(resp)
		writeMu.Lock()
		defer writeMu.Unlock()
		fmt.Println(string(line))
	}

	sc := bufio.NewScanner(os.Stdin)
	sc.Buffer(make([]byte, 0, 64*1024), 16*1024*1024)
	for sc.Scan() {
		line := sc.Bytes()
		if len(line) == 0 {
			continue
		}
		var req CLIRequest
		if err := json.Unmarshal(line, &req); err != nil {
			write(CLIResponse{ID: "", OK: false, Error: "bad request json: " + err.Error()})
			continue
		}
		data, err := dispatchCLI(eng, &req)
		if err != nil {
			write(CLIResponse{ID: req.ID, OK: false, Error: err.Error()})
			continue
		}
		write(CLIResponse{ID: req.ID, OK: true, Data: data})
		if req.Cmd == "shutdown" {
			_ = eng.jrn.Close()
			return 0
		}
	}
	if err := sc.Err(); err != nil {
		fmt.Fprintf(os.Stderr, "stdin read error: %v\n", err)
		return 2
	}
	_ = eng.jrn.Close()
	return 0
}

func dispatchCLI(eng *Engine, req *CLIRequest) (any, error) {
	switch req.Cmd {
	case "ping":
		return map[string]any{"pong": true, "root": eng.L.Root, "pid": os.Getpid()}, nil
	case "state":
		return eng.State(), nil
	case "package":
		pkg, plan, disk, err := eng.PackagePreview()
		if err != nil {
			return nil, err
		}
		return map[string]any{"package": pkg, "plan": plan, "disk": disk}, nil
	case "preview-scenario":
		plan, disk, err := eng.ScenarioPreview(req.Scenario)
		if err != nil {
			return nil, err
		}
		return map[string]any{"plan": plan, "disk": disk}, nil
	case "start":
		run, err := eng.StartRun(StartRequest{
			Mode:               req.Mode,
			Scenario:           req.Scenario,
			Seed:               req.Seed,
			FailStepID:         req.FailStepID,
			CrashAfterStep:     req.CrashAfterStep,
			InterruptAfterStep: req.InterruptAfterStep,
		})
		if err != nil {
			return nil, err
		}
		return run, nil
	case "cancel":
		if err := eng.Cancel(); err != nil {
			return nil, err
		}
		return eng.State(), nil
	case "resume":
		run, err := eng.Resume(ResumeRequest{Action: req.Action})
		if err != nil {
			return nil, err
		}
		return run, nil
	case "restart-engine":
		return eng.RestartEngine()
	case "reset":
		return eng.Reset(req.SeedKind)
	case "external-modify":
		return eng.ExternalModify(ExternalModifyRequest{
			RelPath: req.RelPath,
			StepID:  req.StepID,
			Content: req.Content,
		})
	case "compare":
		return eng.Compare(req.RunID, req.StepID)
	case "journal":
		return eng.JournalTail(req.Limit)
	case "shutdown":
		return map[string]any{"bye": true}, nil
	default:
		return nil, fmt.Errorf("未知命令 %q", req.Cmd)
	}
}
