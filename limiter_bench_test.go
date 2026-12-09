package httprate

import (
	"fmt"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"
)

// BenchmarkOnLimitStable measures the steady-state allocation cost of one
// rate-limit decision with 20k distinct active keys (the 15k-25k/window range).
func BenchmarkOnLimitStable(b *testing.B) {
	const activeKeys = 20000
	rl := NewRateLimiter(activeKeys*10, time.Minute)
	req := httptest.NewRequest(http.MethodGet, "/api", nil)
	w := httptest.NewRecorder()
	keys := make([]string, activeKeys)
	for i := range keys {
		keys[i] = fmt.Sprintf("10.%d.%d.%d", i>>16, (i>>8)&255, i&255)
	}
	// Prime every key so maps are already at steady-state size.
	for _, k := range keys {
		rl.OnLimit(w, req, k)
	}
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		rl.OnLimit(w, req, keys[i%activeKeys])
	}
}
