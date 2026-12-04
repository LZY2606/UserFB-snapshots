package main

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

// TestSeedFixtureMatchesBrowserSeed 读取由 scripts/export-seed.mjs 从
// web/engine.mjs 的 SEED_LAYOUT 导出的同一份布局，确认 Go 校验服务对它判合法。
func TestSeedFixtureMatchesBrowserSeed(t *testing.T) {
	path := filepath.Join("testdata", "seed-layout.json")
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Skipf("缺少 %s，可运行 node scripts/export-seed.mjs 生成", path)
	}
	var layout Layout
	if err := json.Unmarshal(raw, &layout); err != nil {
		t.Fatalf("夹具 JSON 解析失败：%v", err)
	}
	report := ValidateLayout(&layout)
	if !report.Valid {
		t.Fatalf("浏览器材料示例种子布局应通过 Go 校验：%+v", report.Findings)
	}
	if len(report.Findings) != 0 {
		t.Fatalf("种子布局不应有任何发现：%+v", report.Findings)
	}

	// 关键身份与材料场景结构必须存在。
	ids := map[string]bool{}
	for _, s := range layout.States {
		ids[s.ID] = true
	}
	for _, id := range []string{"root", "acute", "double", "diaeresis", "tilde"} {
		if !ids[id] {
			t.Errorf("种子布局缺少稳定状态 id：%s", id)
		}
	}
	var acuteFallback string
	for _, s := range layout.States {
		if s.ID == "acute" {
			acuteFallback = s.Fallback
		}
	}
	if acuteFallback != "´" {
		t.Errorf("acute fallback = %q，期望 ´", acuteFallback)
	}
}
