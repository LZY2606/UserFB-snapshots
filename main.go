// Command docmacro-workbench 启动文档宏安全工作台：
// Go 标准库实现的限定指令解释器 + 两阶段预览/批准 API + 原生浏览器界面。
//
// 默认在 127.0.0.1:8787 提供服务，工作区为 ./workspace，状态目录为 ./.workbench。
// 仅监听本机回环地址，不发起任何网络请求。
package main

import (
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"path/filepath"

	"docmacro/internal/wb"
	"docmacro/internal/web"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8787", "HTTP 监听地址（仅建议本机回环）")
	workspace := flag.String("workspace", "workspace", "宏沙箱工作区根目录（相对路径相对于当前工作目录）")
	stateDir := flag.String("state", ".workbench", "计划/批准记录目录（建议在工作区之外）")
	unixSocket := flag.String("unix", "", "若设置，则通过 Unix 域套接字监听（替代 -addr）")
	stdio := flag.Bool("stdio", false, "通过 stdin/stdout JSON 行提供测试桥（不监听端口）")
	flag.Parse()

	wsAbs, err := filepath.Abs(*workspace)
	if err != nil {
		log.Fatalf("工作区路径无效：%v", err)
	}
	stAbs, err := filepath.Abs(*stateDir)
	if err != nil {
		log.Fatalf("状态目录路径无效：%v", err)
	}
	if err := wb.InitWorkspace(wsAbs, stAbs, false); err != nil {
		log.Fatalf("初始化工作区失败：%v", err)
	}

	srv := wb.NewServer(wsAbs, stAbs, web.FS)

	if *stdio {
		log.Printf("docmacro-workbench stdio 桥已启动（workspace=%s state=%s）", wsAbs, stAbs)
		if err := srv.RunStdio(); err != nil {
			log.Fatalf("stdio 桥退出：%v", err)
		}
		return
	}

	var listener net.Listener
	if *unixSocket != "" {
		_ = os.Remove(*unixSocket)
		l, err := net.Listen("unix", *unixSocket)
		if err != nil {
			log.Fatalf("监听 Unix 套接字失败：%v", err)
		}
		listener = l
		fmt.Printf("WB_READY unix:%s\n", *unixSocket)
	} else {
		l, err := net.Listen("tcp", *addr)
		if err != nil {
			log.Fatalf("监听 %s 失败：%v（若在受限沙箱中，可在本机终端直接运行，或在沙箱设置中允许本地绑定）", *addr, err)
		}
		listener = l
		fmt.Printf("WB_READY http://%s\n", l.Addr().String())
	}

	httpSrv := &http.Server{Handler: srv.Handler()}
	log.Printf("文档宏安全工作台已启动：浏览器打开 http://%s （工作区 %s）", listenAddrHint(*addr, *unixSocket), wsAbs)
	if err := httpSrv.Serve(listener); err != nil && err != http.ErrServerClosed {
		log.Fatalf("HTTP 服务退出：%v", err)
	}
}

func listenAddrHint(addr, unix string) string {
	if unix != "" {
		return "unix:" + unix
	}
	return addr
}
