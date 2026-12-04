// server 提供笔压设置页、手写板页面和设备配置 API。
// 启动：go run ./cmd/server  默认监听 127.0.0.1:8080。
package main

import (
	"flag"
	"fmt"
	"net"
	"net/http"
	"os"

	"penapp/internal/store"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "监听地址")
	dir := flag.String("dir", "web", "静态页面目录")
	flag.Parse()

	st := store.New()
	mux := http.NewServeMux()
	st.RegisterRoutes(mux)
	mux.Handle("/", http.FileServer(http.Dir(*dir)))

	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		fmt.Fprintln(os.Stderr, "SERVER_ERROR "+err.Error())
		os.Exit(1)
	}
	fmt.Println("SERVER_READY http://" + ln.Addr().String())
	if err := http.Serve(ln, mux); err != nil {
		fmt.Fprintln(os.Stderr, "SERVER_ERROR "+err.Error())
		os.Exit(1)
	}
}
