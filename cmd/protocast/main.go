// protocast is an offline browser prototype orchestrator/player for a
// simulated device setup flow. Two front ends share one engine:
//
//	protocast -http :8080 -data ./data   browser app (localhost only)
//	protocast -stdio -data ./data        newline-delimited JSON console
//
// The stdio mode exists so the real engine can be driven in environments
// where binding a TCP port is not permitted.
package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net/http"
	"os"

	"protocast/internal/engine"
	"protocast/internal/model"
	"protocast/internal/store"
	"protocast/internal/webapi"
)

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "protocast:", err)
		os.Exit(1)
	}
}

func run() error {
	var (
		httpAddr = flag.String("http", "127.0.0.1:8080", "HTTP 监听地址（仅本机）")
		dataDir  = flag.String("data", "./data", "数据目录")
		stdio    = flag.Bool("stdio", false, "使用标准输入输出 JSON 行控制台")
	)
	flag.Parse()

	st, err := store.Open(*dataDir)
	if err != nil {
		return err
	}
	eng := engine.New(st)

	if *stdio {
		return runStdio(eng, os.Stdin, os.Stdout)
	}
	srv := webapi.New(eng)
	fmt.Fprintf(os.Stderr, "protocast 监听 http://%s （数据目录 %s，仅离线模拟）\n", *httpAddr, *dataDir)
	httpSrv := &http.Server{Addr: *httpAddr, Handler: srv.Handler()}
	return httpSrv.ListenAndServe()
}

// stdioEnvelope is one request/response line on the console.
type stdioEnvelope struct {
	Op          string           `json:"op"`
	ID          string           `json:"id,omitempty"`
	Prototype   *json.RawMessage `json:"prototype,omitempty"`
	PrototypeID string           `json:"prototype_id,omitempty"`
	SessionID   string           `json:"session_id,omitempty"`
	ButtonID    string           `json:"button_id,omitempty"`
	NodeID      string           `json:"node_id,omitempty"`
	RequestID   string           `json:"request_id,omitempty"`
}

func runStdio(eng *engine.Engine, in io.Reader, out io.Writer) error {
	scanner := bufio.NewScanner(in)
	scanner.Buffer(make([]byte, 0, 64*1024), 8*1024*1024)
	enc := json.NewEncoder(out)
	writer := func(v any) error { return enc.Encode(v) }
	for scanner.Scan() {
		line := scanner.Bytes()
		if len(line) == 0 {
			continue
		}
		var env stdioEnvelope
		if err := json.Unmarshal(line, &env); err != nil {
			_ = writer(map[string]any{"ok": false, "error": "JSON 解析失败: " + err.Error()})
			continue
		}
		data, err := dispatch(eng, &env)
		if err != nil {
			_ = writer(map[string]any{"ok": false, "op": env.Op, "error": err.Error()})
			continue
		}
		_ = writer(map[string]any{"ok": true, "op": env.Op, "data": data})
	}
	return scanner.Err()
}

func dispatch(eng *engine.Engine, env *stdioEnvelope) (any, error) {
	switch env.Op {
	case "ping":
		return map[string]string{"service": "protocast", "mode": "stdio"}, nil
	case "seed":
		return eng.SeedSample()
	case "prototypes":
		return eng.ListPrototypes(), nil
	case "save":
		if env.Prototype == nil {
			return nil, errors.New("save 需要 prototype 字段")
		}
		var p model.Prototype
		if err := json.Unmarshal(*env.Prototype, &p); err != nil {
			return nil, errors.New("prototype 解析失败: " + err.Error())
		}
		if err := eng.SavePrototype(&p); err != nil {
			return nil, err
		}
		return &p, nil
	case "sessions":
		return eng.ListSessions(), nil
	case "start":
		if env.PrototypeID == "" {
			return nil, errors.New("start 需要 prototype_id")
		}
		return eng.StartSession(env.PrototypeID)
	case "view":
		return eng.View(env.SessionID)
	case "press":
		return eng.PressButton(env.SessionID, env.ButtonID)
	case "rewind":
		if _, err := eng.Rewind(env.SessionID, env.NodeID); err != nil {
			return nil, err
		}
		return eng.View(env.SessionID)
	case "requests":
		return map[string]any{"all": eng.ListRequests(), "pending": eng.PendingRequests()}, nil
	case "confirm":
		return eng.ConfirmRequest(env.RequestID)
	default:
		return nil, fmt.Errorf("未知操作 %q", env.Op)
	}
}
