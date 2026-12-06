// Command installwizard is an offline, demoable install wizard for an
// intranet desktop application. The Go process performs every file operation
// inside one operator-designated temporary root; the browser UI (embedded
// vanilla JS/CSS) renders the plan, progress, cancel and recovery views.
//
// Subcommands:
//
//	serve  start the browser wizard HTTP server (default)
//	cli    line-delimited JSON protocol on stdin/stdout (automation/checks)
//	demo   create/reset a demo root under the temp dir, seed it and serve
package main

import (
	"embed"
	"flag"
	"fmt"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"time"

	"installwizard/internal/wiz"
)

//go:embed all:web
var webAssets embed.FS

func main() {
	log.SetFlags(log.LstdFlags | log.Lmicroseconds)
	args := os.Args[1:]
	cmd := "serve"
	if len(args) > 0 && !startsWithDash(args[0]) {
		cmd = args[0]
		args = args[1:]
	}
	switch cmd {
	case "serve":
		os.Exit(runServe(args))
	case "cli":
		os.Exit(runCLI(args))
	case "demo":
		os.Exit(runDemo(args))
	case "-h", "--help", "help":
		printUsage()
	default:
		fmt.Fprintf(os.Stderr, "未知子命令 %q\n\n", cmd)
		printUsage()
		os.Exit(2)
	}
}

func startsWithDash(s string) bool { return len(s) > 0 && s[0] == '-' }

func printUsage() {
	fmt.Fprint(os.Stderr, `安装向导 installwizard —— 只在指定临时目录内操作，不联网、不写系统目录/注册表。

用法:
  installwizard serve [--root DIR] [--package DIR/MANIFEST] [--addr 127.0.0.1:18080] [--step-delayms 400]
  installwizard cli   [--root DIR] [--package DIR/MANIFEST] [--step-delayms 0]
  installwizard demo  [--root DIR] [--package DIR] [--addr 127.0.0.1:18080]

浏览器打开启动时打印的 WIZARD_READY URL。自动化检查通过 cli 的行 JSON 协议驱动。
`)
}

type commonFlags struct {
	root      string
	pkg       string
	addr      string
	delayMS   int
}

func parseCommon(args []string, defaultAddr string, defaultDelay int) (*commonFlags, *flag.FlagSet) {
	fs := flag.NewFlagSet("installwizard", flag.ContinueOnError)
	fs.SetOutput(os.Stderr)
	c := &commonFlags{
		root:    filepath.Join(os.TempDir(), "install-wizard-demo"),
		pkg:     "materials",
		addr:    defaultAddr,
		delayMS: defaultDelay,
	}
	fs.StringVar(&c.root, "root", c.root, "唯一允许写入的临时工作目录")
	fs.StringVar(&c.pkg, "package", c.pkg, "材料包目录或 materials/manifest.json 路径")
	fs.StringVar(&c.addr, "addr", c.addr, "HTTP 监听地址（浏览器模式）")
	fs.IntVar(&c.delayMS, "step-delayms", c.delayMS, "每步之间的演示延迟毫秒（自动化设 0）")
	_ = fs.Parse(args)
	return c, fs
}

func runCLI(args []string) int {
	c, _ := parseCommon(args, "", 0)
	cfg := wiz.Config{
		Root:       c.root,
		PackageArg: c.pkg,
		StepDelay:  time.Duration(c.delayMS) * time.Millisecond,
	}
	return wiz.RunCLI(cfg)
}

func runDemo(args []string) int {
	c, _ := parseCommon(args, "127.0.0.1:18080", 450)
	eng, err := wiz.NewEngine(wiz.Config{
		Root:       c.root,
		PackageArg: c.pkg,
		StepDelay:  time.Duration(c.delayMS) * time.Millisecond,
	})
	if err != nil {
		log.Fatalf("初始化失败: %v", err)
	}
	if _, err := eng.Reset("package"); err != nil {
		log.Fatalf("重置演示环境失败: %v", err)
	}
	log.Printf("演示根目录（唯一可写范围）: %s", c.root)
	return serve(eng, c.addr)
}

func runServe(args []string) int {
	c, _ := parseCommon(args, "127.0.0.1:18080", 400)
	eng, err := wiz.NewEngine(wiz.Config{
		Root:       c.root,
		PackageArg: c.pkg,
		StepDelay:  time.Duration(c.delayMS) * time.Millisecond,
	})
	if err != nil {
		log.Fatalf("初始化失败: %v", err)
	}
	log.Printf("安装向导根目录（唯一可写范围）: %s", c.root)
	log.Printf("材料包清单: %s", c.pkg)
	return serve(eng, c.addr)
}

func serve(eng *wiz.Engine, addr string) int {
	webSub, err := fs.Sub(webAssets, "web")
	if err != nil {
		log.Fatalf("嵌入前端资源失败: %v", err)
	}
	srv := wiz.NewServer(eng, webSub)

	ln, err := net.Listen("tcp", addr)
	if err != nil {
		log.Fatalf("监听 %s 失败（若在受限沙箱中，本地端口绑定可能被禁止；可在你自己的终端运行 scripts/demo.sh，或允许 sandbox.network.allowLocalBinding）: %v", addr, err)
	}
	url := "http://" + ln.Addr().String() + "/"
	// Machine-readable ready line consumed by automation; also friendly line.
	fmt.Printf("WIZARD_READY %s root=%s\n", url, eng.State().Root)
	log.Printf("浏览器打开: %s", url)
	httpSrv := &http.Server{
		Handler:              srv.Handler(),
		ReadHeaderTimeout:    10 * time.Second,
	}
	if err := httpSrv.Serve(ln); err != nil && err != http.ErrServerClosed {
		log.Fatalf("HTTP 服务退出: %v", err)
	}
	return 0
}
