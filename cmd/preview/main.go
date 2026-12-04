package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"net/http"
	"os"
	"strings"

	"ssrf-demo/internal/demo"
)

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "用法: preview <fetch|serve> ...")
		os.Exit(2)
	}
	switch os.Args[1] {
	case "fetch":
		fs := flag.NewFlagSet("fetch", flag.ExitOnError)
		allow := fs.String("allow", "", "覆盖默认白名单（逗号分隔的主机名）")
		fs.Parse(os.Args[2:])
		if fs.NArg() != 1 {
			fmt.Fprintln(os.Stderr, "用法: preview fetch [--allow host1,host2] <url>")
			os.Exit(2)
		}
		pol := demo.DefaultPolicy()
		if *allow != "" {
			pol = pol.WithHosts(strings.Split(*allow, ","))
		}
		res := demo.Fetch(context.Background(), demo.NewDemoNet(), pol, fs.Arg(0))
		enc := json.NewEncoder(os.Stdout)
		enc.SetIndent("", "  ")
		enc.Encode(res)
	case "serve":
		fs := flag.NewFlagSet("serve", flag.ExitOnError)
		addr := fs.String("addr", "127.0.0.1:8080", "监听地址")
		fs.Parse(os.Args[2:])
		if err := serve(*addr); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
	default:
		fmt.Fprintln(os.Stderr, "未知子命令: "+os.Args[1])
		os.Exit(2)
	}
}

func serve(addr string) error {
	mux := http.NewServeMux()
	mux.HandleFunc("/api/fetch", func(w http.ResponseWriter, r *http.Request) {
		u := r.URL.Query().Get("url")
		res := demo.Fetch(r.Context(), demo.NewDemoNet(), demo.DefaultPolicy(), u)
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		json.NewEncoder(w).Encode(res)
	})
	mux.HandleFunc("/api/scenarios", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		json.NewEncoder(w).Encode(demo.Scenarios())
	})
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		http.ServeFile(w, r, "web/index.html")
	})
	fmt.Printf("SSRF 防护演示已启动: http://%s （全部流量为本地模拟，不访问公网）\n", addr)
	return http.ListenAndServe(addr, mux)
}
