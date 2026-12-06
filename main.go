// Command flowprototype runs the offline device-setup prototype: a Go HTTP
// service that persists orchestration definitions and playback sessions,
// plus the embedded browser application.
//
// Environment:
//
//	PORT     TCP port to listen on (default 8080)
//	ADDR     full listen address, overrides PORT (default 127.0.0.1:PORT)
//	DATA_DIR directory for JSON persistence (default ./data)
package main

import (
	"context"
	"embed"
	"errors"
	"fmt"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"

	"flowprototype/internal/seed"
	"flowprototype/internal/server"
	"flowprototype/internal/store"
)

//go:embed web
var webEmbed embed.FS

func envOr(key, fallback string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return fallback
}

func main() {
	log.SetFlags(log.LstdFlags | log.Lmicroseconds)

	dataDir := envOr("DATA_DIR", "data")
	st, err := store.Open(dataDir)
	if err != nil {
		log.Fatalf("打开存储失败：%v", err)
	}
	if err := seed.SeedIfEmpty(st); err != nil {
		log.Printf("警告：示例数据初始化失败：%v", err)
	}

	webSub, err := fs.Sub(webEmbed, "web")
	if err != nil {
		log.Fatalf("嵌入前端资源失败：%v", err)
	}
	srv := server.New(st, webSub)

	addr := envOr("ADDR", "127.0.0.1:"+envOr("PORT", "8080"))
	ln, err := net.Listen("tcp", addr)
	if err != nil {
		fmt.Fprintf(os.Stderr, "无法监听 %s：%v\n", addr, err)
		fmt.Fprintln(os.Stderr, "提示：若在沙箱中运行且看到 EPERM，需要允许本地端口绑定，或在你自己的终端中执行 `go run .`。")
		os.Exit(1)
	}

	httpServer := &http.Server{
		Handler:           srv.Handler(),
		ReadHeaderTimeout: 10 * time.Second,
	}

	go func() {
		log.Printf("DeviceFlow 原型服务已启动：http://%s/ （数据目录 %s）", ln.Addr().String(), dataDir)
		fmt.Printf("FLOW_PLAYER_READY http://%s/\n", ln.Addr().String())
		if err := httpServer.Serve(ln); err != nil && !errors.Is(err, http.ErrServerClosed) {
			log.Fatalf("HTTP 服务失败：%v", err)
		}
	}()

	stop := make(chan os.Signal, 1)
	signal.Notify(stop, os.Interrupt, syscall.SIGTERM)
	<-stop
	log.Printf("正在关闭服务…")
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	if err := httpServer.Shutdown(ctx); err != nil {
		log.Printf("关闭超时：%v", err)
	}
}
