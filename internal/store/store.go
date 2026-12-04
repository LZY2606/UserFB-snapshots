// Package store 保存各笔设备的已发布配置，负责草稿校验与版本递增。
// 只使用标准库，不接在线服务。
package store

import (
	"encoding/json"
	"fmt"
	"net/http"
	"sort"
	"sync"
)

// Config 是一份已发布的设备配置。Version 由服务端单调递增分配。
type Config struct {
	Version  int          `json:"version"`
	DeviceID string       `json:"deviceId"`
	Curve    [][2]float64 `json:"curve"`
	Press    float64      `json:"press"`
	Release  float64      `json:"release"`
}

// Draft 是设置页提交的待发布草稿。
type Draft struct {
	Curve   [][2]float64 `json:"curve"`
	Press   float64      `json:"press"`
	Release float64      `json:"release"`
}

// ValidateCurve 校验曲线：控制点输入输出都在 0..1，输入严格递增、
// 输出不减，首点固定 (0,0)、末点固定 (1,1)。
func ValidateCurve(curve [][2]float64) []string {
	var errs []string
	if len(curve) < 2 {
		return append(errs, "曲线至少需要2个控制点")
	}
	for i, p := range curve {
		if p[0] < 0 || p[0] > 1 || p[1] < 0 || p[1] > 1 {
			errs = append(errs, fmt.Sprintf("控制点%d超出0..1范围", i))
		}
		if i > 0 {
			if !(p[0] > curve[i-1][0]) {
				errs = append(errs, fmt.Sprintf("控制点%d输入未严格递增", i))
			}
			if !(p[1] >= curve[i-1][1]) {
				errs = append(errs, fmt.Sprintf("控制点%d输出下降", i))
			}
		}
	}
	if curve[0] != [2]float64{0, 0} {
		errs = append(errs, "首点必须固定为(0,0)")
	}
	if curve[len(curve)-1] != [2]float64{1, 1} {
		errs = append(errs, "末点必须固定为(1,1)")
	}
	return errs
}

// ValidateThresholds 校验接触阈值：都在 0..1 且 press 必须大于 release，
// 避免压力在边界来回抖动。
func ValidateThresholds(press, release float64) []string {
	var errs []string
	if press < 0 || press > 1 || release < 0 || release > 1 {
		errs = append(errs, "press/release必须在0..1之间")
	}
	if !(press > release) {
		errs = append(errs, "press必须大于release")
	}
	return errs
}

// Store 是线程安全的设备配置存储。
type Store struct {
	mu      sync.Mutex
	configs map[string]Config
}

// New 返回带有样例设备配置的存储。设备ID是显式样例字符串，
// 不根据浏览器硬件指纹推断。
func New() *Store {
	s := &Store{configs: map[string]Config{}}
	s.configs["pen-a"] = Config{
		Version: 1, DeviceID: "pen-a",
		Curve: [][2]float64{{0, 0}, {0.5, 0.2}, {1, 1}},
		Press: 0.2, Release: 0.1,
	}
	s.configs["pen-b"] = Config{
		Version: 1, DeviceID: "pen-b",
		Curve: [][2]float64{{0, 0}, {0.3, 0.55}, {0.7, 0.8}, {1, 1}},
		Press: 0.3, Release: 0.15,
	}
	return s
}

// Devices 返回已知设备ID列表。
func (s *Store) Devices() []string {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]string, 0, len(s.configs))
	for id := range s.configs {
		out = append(out, id)
	}
	sort.Strings(out)
	return out
}

// Get 返回设备当前已发布配置。
func (s *Store) Get(id string) (Config, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	c, ok := s.configs[id]
	return c, ok
}

// Publish 校验草稿；合法则版本递增并整体发布。非法草稿整体被拒绝，
// 不会发布半条曲线，已发布配置保持不变。
func (s *Store) Publish(id string, d Draft) (Config, []string) {
	errs := append(ValidateCurve(d.Curve), ValidateThresholds(d.Press, d.Release)...)
	if len(errs) > 0 {
		return Config{}, errs
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	cur, ok := s.configs[id]
	if !ok {
		return Config{}, []string{"未知设备: " + id}
	}
	next := Config{Version: cur.Version + 1, DeviceID: id, Curve: d.Curve, Press: d.Press, Release: d.Release}
	s.configs[id] = next
	return next, nil
}

// RegisterRoutes 把 HTTP API 挂到 mux 上。
func (s *Store) RegisterRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/devices", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, s.Devices())
	})
	mux.HandleFunc("GET /api/devices/{id}/config", func(w http.ResponseWriter, r *http.Request) {
		c, ok := s.Get(r.PathValue("id"))
		if !ok {
			writeJSON(w, http.StatusNotFound, map[string]any{"errors": []string{"未知设备"}})
			return
		}
		writeJSON(w, http.StatusOK, c)
	})
	mux.HandleFunc("POST /api/devices/{id}/config", func(w http.ResponseWriter, r *http.Request) {
		var d Draft
		if err := json.NewDecoder(r.Body).Decode(&d); err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"errors": []string{"请求体不是合法JSON"}})
			return
		}
		cfg, errs := s.Publish(r.PathValue("id"), d)
		if len(errs) > 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"errors": errs})
			return
		}
		writeJSON(w, http.StatusOK, cfg)
	})
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}
