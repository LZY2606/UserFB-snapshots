// main.go 两种运行方式：
//   - 默认：HTTP 服务，提供静态界面 + JSON API（浏览器演示）
//   - -stdio：标准输入输出 JSON Lines 模式（每行一个请求/响应），
//     供自动化检查在无网络权限的环境中驱动同一实现。
package main

import (
	"bufio"
	_ "embed"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"time"
)

//go:embed static/index.html
var indexHTML []byte

type channelFile struct {
	ChannelIDHex string `json:"channelIDHex"`
	RootKeyHex   string `json:"rootKeyHex"`
}

func loadInitialState(channelPath string) (*State, error) {
	data, err := os.ReadFile(channelPath)
	if err != nil {
		return nil, err
	}
	var cf channelFile
	if err := json.Unmarshal(data, &cf); err != nil {
		return nil, err
	}
	chID, err := hex.DecodeString(cf.ChannelIDHex)
	if err != nil {
		return nil, fmt.Errorf("channelIDHex 解析失败: %w", err)
	}
	root, err := hex.DecodeString(cf.RootKeyHex)
	if err != nil {
		return nil, fmt.Errorf("rootKeyHex 解析失败: %w", err)
	}
	return NewState(chID, root)
}

type server struct {
	engine      *Engine
	store       *FileStore
	channelPath string
}

// ---- 统一的操作分发（HTTP 与 stdio 共用同一实现） ----

func decodeParams[T any](raw json.RawMessage) (T, bool) {
	var v T
	if len(raw) == 0 {
		return v, true
	}
	return v, json.Unmarshal(raw, &v) == nil
}

func (s *server) doSend(raw json.RawMessage) any {
	p, ok := decodeParams[struct {
		ID      string `json:"id"`
		Payload string `json:"payload"`
	}](raw)
	if !ok {
		return map[string]any{"ok": false, "error": "请求格式错误"}
	}
	frame, index, reused, err := s.engine.Send(p.ID, p.Payload)
	if err != nil {
		return map[string]any{"ok": false, "error": err.Error()}
	}
	return map[string]any{"ok": true, "index": index, "frameHex": hex.EncodeToString(frame), "reused": reused}
}

func (s *server) doReceive(raw json.RawMessage) any {
	p, ok := decodeParams[struct {
		FrameHex string `json:"frameHex"`
	}](raw)
	if !ok {
		return map[string]any{"ok": false, "error": "请求格式错误"}
	}
	frame, err := hex.DecodeString(p.FrameHex)
	if err != nil {
		return map[string]any{"ok": false, "error": "帧 hex 解析失败"}
	}
	pt, index, err := s.engine.Receive(frame)
	if err != nil {
		return map[string]any{"ok": false, "index": index, "error": err.Error()}
	}
	return map[string]any{"ok": true, "index": index, "plaintext": pt}
}

func (s *server) doPersist(raw json.RawMessage) any {
	p, ok := decodeParams[struct {
		Fail bool `json:"fail"`
	}](raw)
	if !ok {
		return map[string]any{"ok": false, "error": "请求格式错误"}
	}
	s.store.SetFail(p.Fail)
	return map[string]any{"ok": true, "persistFail": s.store.Failing()}
}

func (s *server) doReset() any {
	st, err := loadInitialState(s.channelPath)
	if err != nil {
		return map[string]any{"ok": false, "error": err.Error()}
	}
	if err := s.engine.Reset(st); err != nil {
		return map[string]any{"ok": false, "error": err.Error()}
	}
	return map[string]any{"ok": true}
}

func (s *server) dispatch(method string, params json.RawMessage) any {
	switch method {
	case "state":
		return s.engine.Snapshot()
	case "send":
		return s.doSend(params)
	case "receive":
		return s.doReceive(params)
	case "persist":
		return s.doPersist(params)
	case "reset":
		return s.doReset()
	default:
		return map[string]any{"ok": false, "error": "未知方法: " + method}
	}
}

// ---- HTTP 模式 ----

func writeJSON(w http.ResponseWriter, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	json.NewEncoder(w).Encode(v)
}

func (s *server) apiHandler(method string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		var raw json.RawMessage
		if r.Body != nil {
			json.NewDecoder(r.Body).Decode(&raw)
		}
		writeJSON(w, s.dispatch(method, raw))
	}
}

func (s *server) routes() *http.ServeMux {
	mux := http.NewServeMux()
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Write(indexHTML)
	})
	mux.HandleFunc("/api/state", s.apiHandler("state"))
	mux.HandleFunc("/api/send", s.apiHandler("send"))
	mux.HandleFunc("/api/receive", s.apiHandler("receive"))
	mux.HandleFunc("/api/persist", s.apiHandler("persist"))
	mux.HandleFunc("/api/reset", s.apiHandler("reset"))
	return mux
}

// ---- stdio 模式 ----

type rpcRequest struct {
	Method string          `json:"method"`
	Params json.RawMessage `json:"params"`
}

func (s *server) serveStdio(idle time.Duration) {
	fmt.Println("READY")
	var timer *time.Timer
	if idle > 0 {
		// 空闲超时自动退出：调用方（如自动化检查）结束后无需显式关闭。
		timer = time.AfterFunc(idle, func() { os.Exit(0) })
		defer timer.Stop()
	}
	sc := bufio.NewScanner(os.Stdin)
	sc.Buffer(make([]byte, 1024*1024), 1024*1024)
	out := bufio.NewWriter(os.Stdout)
	for sc.Scan() {
		var req rpcRequest
		if err := json.Unmarshal(sc.Bytes(), &req); err != nil {
			continue
		}
		data, _ := json.Marshal(s.dispatch(req.Method, req.Params))
		out.Write(data)
		out.WriteByte('\n')
		out.Flush()
		if timer != nil {
			timer.Reset(idle)
		}
	}
}

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "监听地址")
	statePath := flag.String("state", "ratchet-state.json", "状态持久化文件路径")
	channelPath := flag.String("channel", "materials/channel.json", "通道样例输入文件")
	stdio := flag.Bool("stdio", false, "使用标准输入输出 JSON Lines 模式（不监听网络）")
	idle := flag.Duration("idle", 5*time.Second, "stdio 模式空闲超时自动退出（0 为不限制）")
	flag.Parse()

	store := NewFileStore(*statePath)
	st, err := store.Load()
	if err != nil {
		log.Fatalf("读取状态文件失败: %v", err)
	}
	if st == nil {
		st, err = loadInitialState(*channelPath)
		if err != nil {
			log.Fatalf("读取通道样例失败: %v", err)
		}
		if err := store.Save(st); err != nil {
			log.Fatalf("初始状态保存失败: %v", err)
		}
	}
	srv := &server{engine: NewEngine(store, st), store: store, channelPath: *channelPath}

	if *stdio {
		srv.serveStdio(*idle)
		return
	}
	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		log.Fatalf("监听失败: %v", err)
	}
	fmt.Println("LISTENING " + ln.Addr().String())
	log.Fatal(http.Serve(ln, srv.routes()))
}
