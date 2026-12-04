// Command gesturelab 启动手势仲裁实验室：Go 保存配置与合成脚本，
// 前端使用原生 JS + Pointer Events 运行可复用仲裁组件。
package main

import (
	"flag"
	"log"
	"net/http"

	"gesturelab/internal/server"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "HTTP 监听地址")
	dataDir := flag.String("data", "data", "数据目录（config.json 与 scripts/）")
	flag.Parse()

	handler, err := server.New(*dataDir)
	if err != nil {
		log.Fatalf("服务初始化失败: %v", err)
	}
	log.Printf("手势仲裁实验室: http://%s （数据目录 %s）", *addr, *dataDir)
	srv := &http.Server{Addr: *addr, Handler: handler}
	if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("服务器退出: %v", err)
	}
}
