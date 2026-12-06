// Command menusim is the local two-sided menu sync simulator relay.
//
// It serves the document page, the native-menu page and the chaos control
// page as static assets, and relays JSON frames between them over SSE + POST.
// Structural increments from the document pass through a manually controllable
// queue that supports hold / drop / out-of-order release.
package main

import (
	"context"
	"embed"
	"errors"
	"flag"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"

	"menusim/internal/server"
)

//go:embed web
var webEmbed embed.FS

func main() {
	addr := flag.String("addr", "127.0.0.1:8787", "TCP listen address")
	unixPath := flag.String("unix", "", "optional Unix socket path (overrides -addr)")
	flag.Parse()

	webSub, err := fs.Sub(webEmbed, "web")
	if err != nil {
		log.Fatalf("embedded web FS: %v", err)
	}
	app := server.New(webSub)

	httpServer := &http.Server{
		Handler:           app.Handler(),
		ReadHeaderTimeout: 10 * time.Second,
	}

	var ln net.Listener
	if *unixPath != "" {
		_ = os.Remove(*unixPath)
		ln, err = net.Listen("unix", *unixPath)
		if err != nil {
			log.Fatalf("listen unix %s: %v", *unixPath, err)
		}
		log.Printf("MenuSim relay listening on unix:%s", *unixPath)
	} else {
		ln, err = net.Listen("tcp", *addr)
		if err != nil {
			log.Fatalf("listen tcp %s: %v\n"+
				"如果是沙箱禁止绑定本地端口(EPERM)，请在沙箱设置中允许 network.localBinding，或在普通终端运行: go run .", *addr, err)
		}
		log.Printf("MenuSim 双面菜单同步模拟器已启动")
		log.Printf("  文档界面   http://%s/document.html", *addr)
		log.Printf("  原生菜单   http://%s/menu.html", *addr)
		log.Printf("  故障控制台 http://%s/control.html", *addr)
		log.Printf("  入口导航   http://%s/", *addr)
	}

	stop := make(chan os.Signal, 1)
	signal.Notify(stop, os.Interrupt, syscall.SIGTERM)

	go func() {
		if err := httpServer.Serve(ln); err != nil && !errors.Is(err, http.ErrServerClosed) {
			log.Fatalf("serve: %v", err)
		}
	}()

	<-stop
	log.Printf("shutting down…")
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	_ = httpServer.Shutdown(ctx)
}
