package web

import (
	"embed"
	"io/fs"
	"net/http"
)

//go:embed all:assets
var embeddedAssets embed.FS

// DefaultProgram 是服务器启动时载入的示例程序，演示递归中的热替换。
const DefaultProgram = `fn f(n) {
  if (n <= 0) {
    return 0;
  }
  return 1 + f(n - 1);
}
print(f(3));
`

// AppHandler 组装 JSON API 与内嵌静态前端，构成完整应用。
// 静态资源被编译进二进制，运行期不读取外部文件，也不执行用户提供的脚本。
func (s *Session) AppHandler() http.Handler {
	mux := http.NewServeMux()
	mux.Handle("/api/", s.Handle())
	static, err := fs.Sub(embeddedAssets, "assets")
	if err != nil {
		panic(err)
	}
	mux.Handle("/", http.FileServer(http.FS(static)))
	return mux
}

// NewDefaultSession 用内置示例程序建立会话。
func NewDefaultSession() (*Session, error) {
	return NewSession(DefaultProgram)
}
