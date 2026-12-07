// Command sheet serves the browser spreadsheet and its JSON API.
//
//	go run ./cmd/sheet
//	# then open http://127.0.0.1:8080/
//
// The server is deliberately tiny: Go owns workbook state and calculation,
// and the browser talks JSON to the same engine used by the checks. There is
// no database, no spreadsheet framework and no external service.
package main

import (
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"

	"fingrid/internal/server"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "监听地址")
	webDir := flag.String("web", "web", "静态资源目录")
	flag.Parse()

	if _, err := os.Stat(*webDir); err != nil {
		log.Fatalf("无法访问静态资源目录 %s：%v", *webDir, err)
	}

	fmt.Printf("表格服务已启动： http://%s/  （Ctrl+C 停止）\n", *addr)
	srv := &http.Server{Addr: *addr, Handler: server.New(os.DirFS(*webDir))}
	log.Fatal(srv.ListenAndServe())
}
