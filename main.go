package main

import (
	"log"
	"net/http"
	"os"
	"strings"
)

func main() {
	// 无端口 JSON CLI：hierlogic check <cmd>，供 test/checks.mjs 与脚本调用真实引擎。
	if len(os.Args) > 1 && os.Args[1] == "check" {
		os.Exit(runCLI(os.Args[2:]))
	}

	addr := os.Getenv("HIERLOGIC_ADDR")
	if addr == "" {
		addr = ":8090"
	}
	dataDir := os.Getenv("HIERLOGIC_DATA_DIR")
	store := NewStore(dataDir)
	srv := NewServer(store)

	display := addr
	if strings.HasPrefix(addr, ":") {
		display = "localhost" + addr
	}
	log.Printf("层级布尔模块编辑应用已启动：http://%s", display)
	log.Printf("（Ctrl+C 停止；可用 HIERLOGIC_ADDR 改端口，HIERLOGIC_DATA_DIR 改持久化目录）")
	if err := http.ListenAndServe(addr, srv.Handler()); err != nil {
		log.Fatal(err)
	}
}
