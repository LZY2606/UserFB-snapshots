// debugd 是热替换教学调试器的 Web 服务器。它只解释受限语言，
// 不执行任意 Go 或 JavaScript：浏览器里跑的是编译进二进制的固定前端，
// 用户输入的“程序”只交给内置解释器处理。
package main

import (
	"flag"
	"log"
	"net/http"

	"hotswap-debugger/internal/web"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "HTTP 监听地址")
	flag.Parse()

	sess, err := web.NewDefaultSession()
	if err != nil {
		log.Fatalf("初始程序编译失败: %v", err)
	}

	var handler http.Handler = sess.AppHandler()
	log.Printf("热替换教学调试器已启动：http://%s （Ctrl-C 退出）", *addr)
	if err := http.ListenAndServe(*addr, handler); err != nil {
		log.Fatal(err)
	}
}
