// Command wizard is the local installation wizard for the offline intranet
// desktop-app demo.
//
// Two modes share the same internal/wizard engine:
//
//   - wizard serve  : starts the browser UI + JSON/SSE API (default mode).
//     All filesystem writes are confined to the -root directory.
//   - wizard engine : JSON-lines protocol over stdin/stdout used by
//     test/checks.mjs and scripts; it performs the same real file operations
//     and journaling without opening a socket.
//
// No network service, registry access or system-directory writes are involved.
package main

import (
	"bufio"
	"embed"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"sync"

	"intranet-wizard/internal/server"
	"intranet-wizard/internal/wizard"
)

//go:embed web
var webEmbed embed.FS

func main() {
	log.SetFlags(log.Ltime | log.Lmsgprefix)
	if len(os.Args) > 1 && os.Args[1] == "engine" {
		runEngineProtocol(os.Args[2:])
		return
	}
	// Accept both `wizard serve [flags]` and `wizard [flags]` (serve is default).
	args := os.Args[1:]
	if len(args) > 0 && args[0] == "serve" {
		args = args[1:]
	}
	if err := runServe(args); err != nil {
		fmt.Fprintln(os.Stderr, "wizard: "+err.Error())
		os.Exit(1)
	}
}

// ---------------------------------------------------------------------------
// serve mode
// ---------------------------------------------------------------------------

func runServe(args []string) error {
	fs := flag.NewFlagSet("serve", flag.ContinueOnError)
	addr := fs.String("addr", "127.0.0.1:18080", "listen address for the browser UI")
	pkgDir := fs.String("package", "package", "installation package directory (contains manifest.json)")
	defaultRoot := filepath.Join(os.TempDir(), "intranet-wizard-demo", "target")
	root := fs.String("root", defaultRoot, "the ONLY directory the installer may write to")
	if err := fs.Parse(args); err != nil {
		return err
	}

	rootAbs, err := filepath.Abs(*root)
	if err != nil {
		return err
	}
	if err := os.MkdirAll(rootAbs, 0o755); err != nil {
		return fmt.Errorf("create target root: %w", err)
	}

	hub := server.NewHub()
	eng, err := wizard.Open(rootAbs, hub.Publish)
	if err != nil {
		return err
	}
	if _, err := eng.AttachPackage(*pkgDir); err != nil {
		return fmt.Errorf("load installation package: %w", err)
	}
	eng.CrashFunc = func() {
		log.Printf("CRASH_FAULT: simulated process interruption after a journaled step; restart with the same -root to recover")
		os.Exit(137)
	}

	srv := server.New(eng, hub, webEmbed)
	httpSrv := &http.Server{
		Addr:              *addr,
		Handler:           server.SecurityHeaders(srv.Handler()),
		ReadHeaderTimeout: 10_000_000_000,
	}

	fmt.Println("==========================================================")
	fmt.Println(" 内网桌面应用安装向导（离线演示）已启动")
	fmt.Printf(" 浏览器操作: http://%s/\n", *addr)
	fmt.Printf(" 写入边界(唯一允许目录): %s\n", rootAbs)
	fmt.Printf(" 安装包目录: %s\n", *pkgDir)
	fmt.Println(" 所有文件操作均在上述目录内；日志: <root>/.wizard-state/journal.json")
	fmt.Println(" 停止服务: Ctrl+C")
	fmt.Println("WIZARD_READY " + *addr)
	fmt.Println("==========================================================")
	if err := httpSrv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		return err
	}
	return nil
}

// ---------------------------------------------------------------------------
// engine stdio JSON-lines protocol
// ---------------------------------------------------------------------------

type protocolRequest struct {
	ID         string             `json:"id"`
	Cmd        string             `json:"cmd"`
	Root       string             `json:"root"`
	PackageDir string             `json:"packageDir"`
	Plan       *inlinePlanPayload `json:"plan"`
	Resume     bool               `json:"resume"`
	Fault      *wizard.Fault      `json:"fault"`
	DelayMS    int64              `json:"delayMs"`
	Rel        string             `json:"rel"`
	Mode       string             `json:"mode"`
	GateID     string             `json:"gateId"`
	Reason     string             `json:"reason"`
}

type inlinePlanPayload struct {
	Steps []wizard.InlineStepSpec `json:"steps"`
}

type protocolWriter struct {
	mu sync.Mutex
	w  io.Writer
}

func (p *protocolWriter) write(v any) {
	p.mu.Lock()
	defer p.mu.Unlock()
	b, err := json.Marshal(v)
	if err != nil {
		return
	}
	_, _ = p.w.Write(append(b, '\n'))
}

func runEngineProtocol(_ []string) {
	pw := &protocolWriter{w: os.Stdout}
	var engMu sync.Mutex
	var eng *wizard.Engine

	sink := func(ev wizard.Event) {
		pw.write(map[string]any{"kind": "event", "event": ev})
	}

	reply := func(id string, result any, err error) {
		if err != nil {
			pw.write(map[string]any{"kind": "response", "id": id, "ok": false, "error": err.Error()})
			return
		}
		pw.write(map[string]any{"kind": "response", "id": id, "ok": true, "result": result})
	}

	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 0, 64*1024), 16*1024*1024)
	for scanner.Scan() {
		line := scanner.Bytes()
		if len(line) == 0 {
			continue
		}
		var req protocolRequest
		if err := json.Unmarshal(line, &req); err != nil {
			pw.write(map[string]any{"kind": "response", "id": "", "ok": false, "error": "bad json: " + err.Error()})
			continue
		}
		go func(req protocolRequest) {
			engMu.Lock()
			current := eng
			engMu.Unlock()

			switch req.Cmd {
			case "hello":
				reply(req.ID, map[string]any{"service": "wizard-engine", "version": "1.0.0"}, nil)

			case "init":
				if req.Root == "" {
					reply(req.ID, nil, fmt.Errorf("init requires root"))
					return
				}
				journalExists := false
				if _, err := os.Stat(filepath.Join(req.Root, wizard.StateDirName, "journal.json")); err == nil {
					journalExists = true
				}
				e, err := wizard.Open(req.Root, sink)
				if err != nil {
					reply(req.ID, nil, err)
					return
				}
				e.CrashFunc = func() { os.Exit(137) }
				engMu.Lock()
				eng = e
				engMu.Unlock()

				resumed := journalExists
				if !journalExists {
					switch {
					case req.PackageDir != "":
						if _, err := e.AttachPackage(req.PackageDir); err != nil {
							reply(req.ID, nil, err)
							return
						}
					case req.Plan != nil && len(req.Plan.Steps) > 0:
						if _, err := e.AttachInline(req.Plan.Steps); err != nil {
							reply(req.ID, nil, err)
							return
						}
					}
				}
				reply(req.ID, map[string]any{
					"resumed": resumed,
					"root":    e.Root(),
					"plan":    e.PlanView(),
					"journal": e.SnapshotJournal(),
					"summary": e.Summary(),
				}, nil)

			case "status":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				reply(req.ID, map[string]any{"journal": current.SnapshotJournal(), "plan": current.PlanView(), "summary": current.Summary(), "running": current.IsRunning()}, nil)

			case "plan":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				reply(req.ID, map[string]any{"plan": current.PlanView()}, nil)

			case "start":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				opts := wizard.RunOptions{Resume: req.Resume, Fault: req.Fault, DelayMS: req.DelayMS}
				go func() { _ = current.Run(opts) }()
				reply(req.ID, map[string]any{"started": true}, nil)

			case "cancel":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				current.Cancel()
				reply(req.ID, map[string]any{"cancelRequested": true}, nil)

			case "release":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				ok := current.ReleaseGate(req.GateID)
				reply(req.ID, map[string]any{"released": ok}, nil)

			case "rollback":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				reason := req.Reason
				if reason == "" {
					reason = "manual-restart-recovery"
				}
				go func() { _, _ = current.RollbackNow(reason) }()
				reply(req.ID, map[string]any{"rollbackStarted": true}, nil)

			case "compare":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				view, err := current.Compare(req.Rel, req.Mode)
				reply(req.ID, map[string]any{"compare": view}, err)

			case "tree":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				nodes, err := current.Tree()
				reply(req.ID, map[string]any{"tree": nodes}, err)

			case "seed":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				seeded, plan, err := current.SeedDemo()
				reply(req.ID, map[string]any{"seeded": seeded, "plan": plan}, err)

			case "reset":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				plan, err := current.Reset()
				reply(req.ID, map[string]any{"plan": plan}, err)

			case "external-edit":
				if current == nil {
					reply(req.ID, nil, fmt.Errorf("not initialized"))
					return
				}
				result, err := current.ExternalDemoEdit(req.Rel, "")
				reply(req.ID, map[string]any{"edit": result}, err)

			default:
				reply(req.ID, nil, fmt.Errorf("unknown command %q", req.Cmd))
			}
		}(req)
	}
	if err := scanner.Err(); err != nil {
		fmt.Fprintln(os.Stderr, "engine protocol scanner error:", err)
	}
}
