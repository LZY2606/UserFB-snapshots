// Command borrowcheck is the Go checking service for the borrowing-graph
// course language.
//
// Subcommands:
//
//	serve [--addr 127.0.0.1:8787]  start HTTP API + browser editor
//	check                            read {"doc": ...} from stdin, print analysis JSON
//	trace                            read {"doc": ..., "assignment": {...}}, print stepped trace
//	replay                           read {"doc": ..., "witness": {...}}, independent replay
//	version                          print version
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"

	"borrowcheck/internal/analyze"
	"borrowcheck/internal/lang"
	"borrowcheck/internal/replay"
	"borrowcheck/internal/server"
)

func main() {
	log.SetFlags(0)
	if len(os.Args) < 2 {
		usage()
		os.Exit(2)
	}
	cmd := os.Args[1]
	args := os.Args[2:]
	switch cmd {
	case "serve":
		runServe(args)
	case "check":
		runCheck()
	case "trace":
		runTrace()
	case "replay":
		runReplay()
	case "version":
		fmt.Println("borrowcheck 1.0.0")
	default:
		fmt.Fprintf(os.Stderr, "未知子命令 %q\n", cmd)
		usage()
		os.Exit(2)
	}
}

func usage() {
	fmt.Fprintln(os.Stderr, "用法: borrowcheck <serve|check|trace|replay|version> [flags]")
	fmt.Fprintln(os.Stderr, "  serve  [--addr 127.0.0.1:8787]  启动检查服务与浏览器编辑页")
	fmt.Fprintln(os.Stderr, "  check  从 stdin 读取 {\"doc\": 材料文档}，输出全开关分析")
	fmt.Fprintln(os.Stderr, "  trace  从 stdin 读取 {\"doc\":..., \"assignment\":{...}}，输出单步轨迹")
	fmt.Fprintln(os.Stderr, "  replay 从 stdin 读取 {\"doc\":..., \"witness\":{...}}，独立重放见证")
}

func runServe(args []string) {
	fs := flag.NewFlagSet("serve", flag.ExitOnError)
	addr := fs.String("addr", envOr("BORROWCHECK_ADDR", "127.0.0.1:8787"), "监听地址")
	if err := fs.Parse(args); err != nil {
		os.Exit(2)
	}
	srv := server.New()
	httpServer := &http.Server{Handler: srv.Handler()}
	// Bind first; only announce readiness once the socket is actually listening.
	listener, err := net.Listen("tcp", *addr)
	if err != nil {
		fmt.Fprintf(os.Stderr, "监听 %s 失败: %v\n", *addr, err)
		fmt.Fprintf(os.Stderr, "若沙箱禁止绑定本地端口，可在本机终端直接运行，或在设置中允许 sandbox.network.allowLocalBinding。\n")
		os.Exit(1)
	}
	actual := listener.Addr().String()
	fmt.Fprintf(os.Stderr, "borrowcheck 检查服务启动: http://%s/\n", actual)
	fmt.Fprintf(os.Stderr, "浏览器打开上面的地址即可使用指令编辑页（Ctrl+C 停止）\n")
	// Machine-readable readiness line used by test harnesses.
	fmt.Printf("READY http://%s/\n", actual)
	_ = os.Stdout.Sync()
	if err := httpServer.Serve(listener); err != nil && err != http.ErrServerClosed {
		fmt.Fprintf(os.Stderr, "服务异常: %v\n", err)
		os.Exit(1)
	}
}

type stdinRequest struct {
	Doc        *lang.Doc            `json:"doc"`
	Assignment map[string]bool       `json:"assignment"`
	Witness    *replay.WitnessInput `json:"witness"`
	LocPath    string               `json:"locPath"`
	Code       string               `json:"code"`
}

func readRequest() (*stdinRequest, error) {
	var req stdinRequest
	dec := json.NewDecoder(os.Stdin)
	if err := dec.Decode(&req); err != nil {
		return nil, fmt.Errorf("解析 stdin JSON 失败: %w", err)
	}
	if req.Doc == nil {
		return nil, fmt.Errorf("请求缺少 doc 字段")
	}
	return &req, nil
}

func emit(v any) {
	b, err := json.MarshalIndent(v, "", "  ")
	if err != nil {
		emitError("INTERNAL", err.Error())
		os.Exit(1)
	}
	fmt.Println(string(b))
}

func emitError(code, msg string, extra ...map[string]any) {
	body := map[string]any{"error": map[string]any{"code": code, "message": msg}}
	if len(extra) > 0 && extra[0] != nil {
		for k, v := range extra[0] {
			body["error"].(map[string]any)[k] = v
		}
	}
	b, _ := json.MarshalIndent(body, "", "  ")
	fmt.Println(string(b))
}

func runCheck() {
	req, err := readRequest()
	if err != nil {
		emitError("BAD_REQUEST", err.Error())
		os.Exit(1)
	}
	res, err := analyze.Run(req.Doc)
	if err != nil {
		emitDocError(err)
		os.Exit(1)
	}
	emit(res)
}

func runTrace() {
	req, err := readRequest()
	if err != nil {
		emitError("BAD_REQUEST", err.Error())
		os.Exit(1)
	}
	res, err := analyze.RunTrace(req.Doc, req.Assignment)
	if err != nil {
		emitDocError(err)
		os.Exit(1)
	}
	emit(res)
}

func runReplay() {
	req, err := readRequest()
	if err != nil {
		emitError("BAD_REQUEST", err.Error())
		os.Exit(1)
	}
	wit := req.Witness
	if wit == nil {
		wit = &replay.WitnessInput{Assignment: req.Assignment, LocPath: req.LocPath, Code: req.Code}
	}
	if req.LocPath != "" {
		wit.LocPath = req.LocPath
	}
	if req.Code != "" {
		wit.Code = req.Code
	}
	res, err := replay.ReplayWitness(req.Doc, wit, wit.LocPath, wit.Code)
	if err != nil {
		var stale *replay.StaleError
		if asStale(err, &stale) {
			emitError("STALE_WITNESS", err.Error(), map[string]any{
				"witnessProgramHash": stale.WitnessHash,
				"currentProgramHash": stale.CurrentHash,
			})
			os.Exit(1)
		}
		emitDocError(err)
		os.Exit(1)
	}
	emit(res)
}

func asStale(err error, target **replay.StaleError) bool {
	for err != nil {
		if s, ok := err.(*replay.StaleError); ok {
			*target = s
			return true
		}
		type unwrapper interface{ Unwrap() error }
		u, ok := err.(unwrapper)
		if !ok {
			return false
		}
		err = u.Unwrap()
	}
	return false
}

func emitDocError(err error) {
	var de *lang.DocError
	if asDocError(err, &de) {
		emitError("DOC_INVALID", err.Error(), map[string]any{"errors": de.Errors})
		return
	}
	emitError("INTERNAL", err.Error())
}

func asDocError(err error, target **lang.DocError) bool {
	for err != nil {
		if d, ok := err.(*lang.DocError); ok {
			*target = d
			return true
		}
		type unwrapper interface{ Unwrap() error }
		u, ok := err.(unwrapper)
		if !ok {
			return false
		}
		err = u.Unwrap()
	}
	return false
}

func envOr(key, def string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return def
}
