// treeserver 是组件导航树应用的唯一入口，支持两种传输：
//
//	默认模式 ：HTTP 服务，浏览器打开 http://127.0.0.1:8080/
//	-cli 模式：从 stdin 逐行读取 JSON 请求、向 stdout 逐行写出 JSON 回复，
//	          与 HTTP 共用同一个 service.Service（供自动化检查使用）。
package main

import (
	"bufio"
	"encoding/json"
	"flag"
	"io/fs"
	"log"
	"net/http"
	"os"

	"component-tree/internal/httpapi"
	"component-tree/internal/service"
	"component-tree/internal/webassets"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "HTTP 监听地址")
	cli := flag.Bool("cli", false, "stdin/stdout 行分隔 JSON 模式")
	flag.Parse()

	svc := service.New()
	// 启动即装入演示组件层级，浏览器与 CLI 都能直接操作。
	if _, err := svc.Handle(service.Request{Op: "seed-demo"}); err != nil {
		log.Fatalf("seed demo: %v", err)
	}

	if *cli {
		runCLI(svc)
		return
	}

	assets, err := fs.Sub(webassets.FS, "web")
	if err != nil {
		log.Fatal(err)
	}
	h := httpapi.New(svc, assets)
	log.Printf("component tree server listening on http://%s/", *addr)
	if err := http.ListenAndServe(*addr, h.Mux()); err != nil {
		log.Fatal(err)
	}
}

// runCLI 每行一个 JSON 请求，每行一个 JSON 回复（错误也以 JSON 行返回）。
func runCLI(svc *service.Service) {
	in := bufio.NewScanner(os.Stdin)
	// 组件数据不大，但显式提高单行上限，避免较大的批量请求被截断。
	in.Buffer(make([]byte, 0, 64*1024), 4*1024*1024)
	out := bufio.NewWriter(os.Stdout)
	defer out.Flush()
	enc := json.NewEncoder(out)
	flush := func() {
		if err := out.Flush(); err != nil {
			log.Println("stdout flush:", err)
		}
	}
	for in.Scan() {
		line := in.Bytes()
		if len(line) == 0 {
			continue
		}
		var req service.Request
		if err := json.Unmarshal(line, &req); err != nil {
			_ = enc.Encode(map[string]any{"ok": false, "error": err.Error()})
			flush()
			continue
		}
		result, err := svc.Handle(req)
		if err != nil {
			_ = enc.Encode(map[string]any{"ok": false, "error": err.Error()})
			flush()
			continue
		}
		_ = enc.Encode(map[string]any{"ok": true, "result": result})
		// 每行立即落盘，调用方按行等待回复，不能等缓冲区凑满。
		flush()
	}
	if err := in.Err(); err != nil {
		log.Println("stdin scan:", err)
	}
}
