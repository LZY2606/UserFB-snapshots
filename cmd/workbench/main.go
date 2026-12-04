// Command workbench 是文档宏安全工作台的本地入口。
//
//	go run ./cmd/workbench                 启动浏览器工作台（默认 127.0.0.1:8080）
//	go run ./cmd/workbench demo            运行全部恶意样例/恢复/回滚自检（打印报告）
//	go run ./cmd/workbench check <name>    运行 normal|counterexample|recovery 场景并输出 JSON
//	go run ./cmd/workbench seed -workspace DIR  仅播种工作区
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"io/fs"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"time"

	"macrobench/internal/workbench"
	"macrobench/web"
)

func main() {
	args := os.Args[1:]
	if len(args) > 0 && !strings.HasPrefix(args[0], "-") {
		switch args[0] {
		case "demo":
			os.Exit(runDemo())
		case "check":
			if len(args) < 2 {
				fmt.Fprintln(os.Stderr, "用法：workbench check <normal|counterexample|recovery>")
				os.Exit(2)
			}
			os.Exit(runCheck(args[1]))
		case "seed":
			fs := flag.NewFlagSet("seed", flag.ExitOnError)
			ws := fs.String("workspace", "./demo-workspace", "演示工作区目录")
			force := fs.Bool("force", false, "覆盖种子文件并清空生成数据")
			_ = fs.Parse(args[1:])
			if err := workbench.SeedWorkspace(*ws, workbench.SeedOptions{Force: *force}); err != nil {
				fmt.Fprintln(os.Stderr, "播种失败：", err)
				os.Exit(1)
			}
			abs, _ := filepath.Abs(*ws)
			fmt.Println("工作区已就绪：", abs)
			return
		case "help", "-h", "--help":
			printUsage()
			return
		default:
			fmt.Fprintf(os.Stderr, "未知子命令 %q\n", args[0])
			printUsage()
			os.Exit(2)
		}
	}
	os.Exit(runServer(args))
}

func printUsage() {
	fmt.Println(`文档宏安全工作台

用法:
  workbench [flags]                 启动本地 HTTP 工作台
  workbench demo                    运行全部安全自检并打印人类可读报告
  workbench check <场景>            运行 normal/counterexample/recovery 并输出 JSON
  workbench seed -workspace DIR     播种演示工作区

服务 flags:
  -addr string       监听地址 (默认 "127.0.0.1:8080")
  -workspace string  工作区目录 (默认 "./demo-workspace")`)
}

func runServer(args []string) int {
	fs := flag.NewFlagSet("workbench", flag.ContinueOnError)
	addr := fs.String("addr", "127.0.0.1:8080", "监听地址")
	ws := fs.String("workspace", "./demo-workspace", "演示工作区目录")
	if err := fs.Parse(args); err != nil {
		return 2
	}

	staticSub, err := fsSubStatic()
	if err != nil {
		fmt.Fprintln(os.Stderr, "加载内嵌前端失败：", err)
		return 1
	}
	srv, err := workbench.NewServer(*ws, staticSub)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	absWS, _ := filepath.Abs(*ws)
	httpSrv := &http.Server{
		Addr:              *addr,
		Handler:           srv.Handler(),
		ReadHeaderTimeout: 10 * time.Second,
	}
	fmt.Println("══════════════════════════════════════════════════")
	fmt.Println(" 文档宏安全工作台已启动")
	fmt.Printf(" 浏览器打开: http://%s/\n", *addr)
	fmt.Printf(" 工作区目录: %s\n", absWS)
	fmt.Println(" 按 Ctrl+C 停止")
	fmt.Println("══════════════════════════════════════════════════")
	if err := httpSrv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		fmt.Fprintln(os.Stderr, "服务器错误：", err)
		return 1
	}
	return 0
}

func fsSubStatic() (fs.FS, error) {
	sub, err := fs.Sub(web.StaticFS, "static")
	if err != nil {
		return nil, err
	}
	return sub, nil
}

func runCheck(name string) int {
	res, err := workbench.RunCheckScenario(name)
	if err != nil {
		out, _ := json.Marshal(map[string]any{"name": name, "ok": false, "error": err.Error()})
		fmt.Println(string(out))
		return 1
	}
	out, err := json.MarshalIndent(res, "", "  ")
	if err != nil {
		fmt.Fprintln(os.Stderr, "JSON 编码失败：", err)
		return 1
	}
	fmt.Println(string(out))
	if !res.OK {
		return 1
	}
	return 0
}

func runDemo() int {
	items := workbench.RunAttackSuite()
	pass := 0
	fmt.Println("文档宏安全工作台 · 恶意样例与安全性质自检")
	fmt.Println("==========================================")
	for i, it := range items {
		mark := "PASS"
		if !it.Pass {
			mark = "FAIL"
		} else {
			pass++
		}
		fmt.Printf("\n[%d/%d] %s  %s\n", i+1, len(items), mark, it.Title)
		fmt.Printf("  预期: %s\n", it.Expected)
		fmt.Printf("  证据: %s\n", it.Evidence)
	}
	fmt.Println("\n==========================================")
	fmt.Printf("结果：%d/%d 项通过\n", pass, len(items))
	if pass != len(items) {
		fmt.Println("存在失败项！")
		return 1
	}
	fmt.Println("全部安全性质验证通过：")
	fmt.Println("  - 越界/绝对路径/符号链接/覆盖源文档/已存在输出/未授权附件/非法指令均在批准前拒绝")
	fmt.Println("  - 诱饵宏无法先展示无害效果再产生额外写入（计划一次性完整枚举）")
	fmt.Println("  - 文档或宏在确认期间变化 → 哈希不一致 → 批准失效并要求重新预览")
	fmt.Println("  - 批准后只执行冻结计划；宏调包不产生额外写入")
	fmt.Println("  - 执行失败事务回滚，不发布半份文档修改")
	return 0
}
