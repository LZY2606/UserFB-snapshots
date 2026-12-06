package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"

	"debuglab/internal/debuglab"
	"debuglab/web"
)

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(2)
	}
	switch os.Args[1] {
	case "serve":
		runServe(os.Args[2:])
	case "replay":
		runReplay(os.Args[2:])
	case "version", "-v", "--version":
		fmt.Println("debuglab 1.0.0 — 受限 Go 子集脚本调试器")
	default:
		fmt.Fprintf(os.Stderr, "未知子命令 %q\n", os.Args[1])
		usage()
		os.Exit(2)
	}
}

func usage() {
	fmt.Fprintln(os.Stderr, "用法:")
	fmt.Fprintln(os.Stderr, "  debuglab serve [--addr 127.0.0.1:8080]   启动浏览器调试器服务")
	fmt.Fprintln(os.Stderr, "  debuglab replay [动作日志.json]            回放动作日志（缺省读 stdin），输出 JSON 报告")
	fmt.Fprintln(os.Stderr, "  debuglab version")
}

func runServe(args []string) {
	fs := flag.NewFlagSet("serve", flag.ExitOnError)
	addr := fs.String("addr", "127.0.0.1:8080", "HTTP 监听地址")
	if err := fs.Parse(args); err != nil {
		os.Exit(2)
	}
	initial, err := web.FS.ReadFile("examples/recursion-replace.mini")
	if err != nil {
		log.Fatalf("读取内置示例失败: %v", err)
	}
	srv, err := debuglab.NewServer(web.FS, string(initial))
	if err != nil {
		log.Fatalf("初始化调试会话失败: %v", err)
	}
	httpSrv := &http.Server{Addr: *addr, Handler: srv.Handler()}
	fmt.Printf("DebugLab 已启动：请用浏览器打开 http://%s\n", *addr)
	fmt.Println("语言子集：let / fn / if / return / print / 整数四则运算 / 函数调用（int64，溢出报错）")
	if err := httpSrv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		fmt.Fprintf(os.Stderr, "服务启动失败: %v\n", err)
		os.Exit(1)
	}
}

func runReplay(args []string) {
	var raw []byte
	var err error
	if len(args) > 0 {
		raw, err = os.ReadFile(args[0])
		if err != nil {
			fmt.Fprintf(os.Stderr, "读取动作日志失败: %v\n", err)
			os.Exit(2)
		}
	} else {
		raw, err = io.ReadAll(os.Stdin)
		if err != nil {
			fmt.Fprintf(os.Stderr, "读取 stdin 失败: %v\n", err)
			os.Exit(2)
		}
	}
	var actions []debuglab.Action
	trimmed := string(raw)
	if len(trimmed) > 0 && (trimmed[0] == '[' || isSpace(trimmed[0])) {
		// 可能是数组；先尝试数组，再尝试日志对象。
		if err := json.Unmarshal(raw, &actions); err != nil {
			var log debuglab.ActionLog
			if err2 := json.Unmarshal(raw, &log); err2 != nil {
				fmt.Fprintf(os.Stderr, "动作日志 JSON 解析失败: %v\n", err)
				os.Exit(2)
			}
			actions = log.Actions
		}
	} else {
		var log debuglab.ActionLog
		if err := json.Unmarshal(raw, &log); err != nil {
			fmt.Fprintf(os.Stderr, "动作日志 JSON 解析失败: %v\n", err)
			os.Exit(2)
		}
		actions = log.Actions
	}
	rep := debuglab.Replay(actions)
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(rep); err != nil {
		fmt.Fprintf(os.Stderr, "输出报告失败: %v\n", err)
		os.Exit(2)
	}
}

func isSpace(b byte) bool {
	return b == ' ' || b == '\t' || b == '\n' || b == '\r'
}
