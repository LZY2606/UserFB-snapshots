package wb

import (
	"bufio"
	"bytes"
	"encoding/json"
	"io"
	"log"
	"net/http/httptest"
	"os"
)

// StdioRequest 是 stdio 测试桥的一行请求。它把请求交给与浏览器完全相同的
// Server.Handler()（真实路由与处理器），因此 test/checks.mjs 不需要监听端口，
// 也不会绕开任何 API 逻辑。
type StdioRequest struct {
	ID     int             `json:"id"`
	Method string          `json:"method"`
	Path   string          `json:"path"`
	Body   json.RawMessage `json:"body"`
}

// StdioResponse 是对应的一行响应，BodyText 为处理器写出的 JSON 原文。
type StdioResponse struct {
	ID       int    `json:"id"`
	Status   int    `json:"status"`
	BodyText string `json:"bodyText"`
}

// RunStdio 从 stdin 逐行读取 JSON 请求并把响应逐行写到 stdout。
// 诊断日志一律写 stderr，保证 stdout 只有协议行。
func (s *Server) RunStdio() error {
	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 0, 64*1024), 64<<20)
	enc := json.NewEncoder(os.Stdout)
	for scanner.Scan() {
		line := scanner.Bytes()
		if len(bytes.TrimSpace(line)) == 0 {
			continue
		}
		var req StdioRequest
		if err := json.Unmarshal(line, &req); err != nil {
			log.Printf("stdio: 无法解析请求行：%v", err)
			continue
		}
		var body io.Reader
		if len(req.Body) > 0 && string(req.Body) != "null" {
			body = bytes.NewReader(req.Body)
		}
		hr := httptest.NewRequest(req.Method, req.Path, body)
		if body != nil {
			hr.Header.Set("Content-Type", "application/json")
		}
		rec := httptest.NewRecorder()
		s.Handler().ServeHTTP(rec, hr)
		resp := StdioResponse{ID: req.ID, Status: rec.Code, BodyText: rec.Body.String()}
		if err := enc.Encode(resp); err != nil {
			return err
		}
	}
	return scanner.Err()
}
