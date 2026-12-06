// Package seed builds the offline demo flow (smart lamp setup) and a
// pre-recorded playback so the UI is meaningful on first launch.
package seed

import (
	"fmt"
	"time"

	"flowprototype/internal/model"
	"flowprototype/internal/store"
)

// DemoFlow returns the canonical device-setup orchestration.
func DemoFlow() *model.Flow {
	now := time.Now().UTC().Format(model.TimestampLayout)
	return &model.Flow{
		ID:          store.DemoFlowID(),
		Name:        "智能台灯 · 离线配网演示",
		Description: "设计团队演示用设备设置流程：条件跳转基于点击前变量快照，赋值按声明顺序执行，设备请求进入本地收集器。",
		StartPageID: "welcome",
		Version:     1,
		CreatedAt:   now,
		UpdatedAt:   now,
		Variables: []model.Variable{
			{ID: "rssi", Name: "信号强度", Type: model.VarInt, Initial: int64(-82), Description: "dBm，整数"},
			{ID: "attempts", Name: "配网尝试次数", Type: model.VarInt, Initial: int64(0)},
			{ID: "wifiOk", Name: "Wi-Fi 已就绪", Type: model.VarBool, Initial: false},
			{ID: "finished", Name: "设置完成", Type: model.VarBool, Initial: false},
		},
		Pages: []model.Page{
			{
				ID:    "welcome",
				Title: "智能台灯设置",
				Body:  "这是设备设置流程的**离线交互原型**，不是真实设备控制。\n\n所有「设备请求」都带唯一 ID 并进入本地请求收集器。\n\n当前信号：{{rssi}} dBm",
				Buttons: []model.Button{
					{
						ID: "b_start", Label: "开始设置", Style: "primary",
						Actions: []model.Action{
							{ID: "a_start_reset", Kind: model.ActionSet, VarID: "attempts", Value: int64(0)},
							{ID: "a_start_goto", Kind: model.ActionGoto, PageID: "scan"},
						},
					},
				},
			},
			{
				ID:    "scan",
				Title: "第 1 步 · 扫描设备",
				Body:  "点击「搜索附近设备」会发出一条 `device.scan` 模拟请求，立即获得唯一 ID 并登记到收集器；是否完成由收集器的确认状态决定。",
				Buttons: []model.Button{
					{
						ID: "b_scan", Label: "搜索附近设备", Style: "primary",
						Actions: []model.Action{
							{ID: "a_scan_req", Kind: model.ActionRequest, Command: "device.scan", Detail: "BLE 扫描 · 客厅", Params: map[string]any{"durationMs": int64(2000), "mode": "active"}},
							{ID: "a_scan_rssi", Kind: model.ActionSet, VarID: "rssi", Value: int64(-54)},
							{ID: "a_scan_goto", Kind: model.ActionGoto, PageID: "found"},
						},
					},
					{
						ID: "b_scan_manual", Label: "手动输入设备码", Style: "secondary",
						Actions: []model.Action{
							{ID: "a_manual_goto", Kind: model.ActionGoto, PageID: "manual"},
						},
					},
				},
			},
			{
				ID:    "manual",
				Title: "手动输入设备码",
				Body:  "备用路径：在真实产品中这里是设备码输入框；原型中直接使用演示设备码 LAMP-07。",
				Buttons: []model.Button{
					{
						ID: "b_manual_next", Label: "使用 LAMP-07 继续", Style: "primary",
						Actions: []model.Action{
							{ID: "a_manual_rssi", Kind: model.ActionSet, VarID: "rssi", Value: int64(-56)},
							{ID: "a_manual_goto", Kind: model.ActionGoto, PageID: "found"},
						},
					},
				},
			},
			{
				ID:    "found",
				Title: "第 2 步 · 发现设备",
				Body:  "发现设备 **智能台灯 LAMP-07**。\n信号强度 {{rssi}} dBm。\n\n点击连接会按声明顺序执行赋值（`attempts + 1`、`rssi + 6`），随后用**点击前快照**中的 rssi 判定 `rssi >= -60`。",
				Buttons: []model.Button{
					{
						ID: "b_connect", Label: "连接 LAMP-07", Style: "primary",
						Actions: []model.Action{
							{ID: "a_conn_attempt", Kind: model.ActionSet, VarID: "attempts", Expr: "attempts + 1"},
							{ID: "a_conn_rssi", Kind: model.ActionSet, VarID: "rssi", Expr: "rssi + 6"},
							{ID: "a_conn_req", Kind: model.ActionRequest, Command: "device.connect", Detail: "智能台灯 LAMP-07", Params: map[string]any{"deviceId": "LAMP-07", "protocol": "BLE"}},
							{ID: "a_conn_goto_ok", Kind: model.ActionGoto, PageID: "wifi", Condition: "rssi >= -60"},
							{ID: "a_conn_goto_weak", Kind: model.ActionGoto, PageID: "weak", Condition: "rssi < -60"},
						},
					},
					{
						ID: "b_found_back", Label: "返回扫描", Style: "ghost",
						Actions: []model.Action{
							{ID: "a_found_back", Kind: model.ActionGoto, PageID: "scan"},
						},
					},
				},
			},
			{
				ID:    "wifi",
				Title: "第 3 步 · 配置 Wi-Fi",
				Body:  "提交 Wi-Fi 配置。跳转条件在**动作发生前**的变量快照上求值。\n\n想看到条件为假的分支：先点「模拟弱信号」把 rssi 降到 -73，再提交。",
				Buttons: []model.Button{
					{
						ID: "b_wifi_submit", Label: "提交 Wi-Fi 并继续", Style: "primary",
						Actions: []model.Action{
							{ID: "a_wifi_ok", Kind: model.ActionSet, VarID: "wifiOk", Value: true},
							{ID: "a_wifi_attempt", Kind: model.ActionSet, VarID: "attempts", Expr: "attempts + 1"},
							{ID: "a_wifi_req", Kind: model.ActionRequest, Command: "device.configure", Detail: "Wi-Fi Home-5G", Params: map[string]any{"ssid": "Home-5G", "band": "5GHz", "security": "WPA2"}},
							{ID: "a_wifi_goto_ok", Kind: model.ActionGoto, PageID: "done", Condition: "rssi >= -60"},
							{ID: "a_wifi_goto_weak", Kind: model.ActionGoto, PageID: "weak", Condition: "rssi < -60"},
						},
					},
					{
						ID: "b_wifi_weak", Label: "模拟弱信号 (-73)", Style: "secondary",
						Actions: []model.Action{
							{ID: "a_wifi_weak_set", Kind: model.ActionSet, VarID: "rssi", Value: int64(-73)},
						},
					},
					{
						ID: "b_wifi_strong", Label: "恢复强信号 (-52)", Style: "ghost",
						Actions: []model.Action{
							{ID: "a_wifi_strong_set", Kind: model.ActionSet, VarID: "rssi", Value: int64(-52)},
						},
					},
				},
			},
			{
				ID:    "weak",
				Title: "信号过弱 · 备用分支",
				Body:  "条件 `rssi >= -60` 在点击前快照上为假（当前 {{rssi}} dBm），因此进入本页。\n\n本次按钮里的赋值不会回溯改变跳转判定——这正是「条件按动作发生前变量求值」的含义。",
				Buttons: []model.Button{
					{
						ID: "b_weak_back", Label: "返回 Wi-Fi 配置", Style: "secondary",
						Actions: []model.Action{
							{ID: "a_weak_back", Kind: model.ActionGoto, PageID: "wifi"},
						},
					},
					{
						ID: "b_weak_force", Label: "调整信号后重试", Style: "primary",
						Actions: []model.Action{
							{ID: "a_weak_fix", Kind: model.ActionSet, VarID: "rssi", Value: int64(-55)},
							{ID: "a_weak_goto", Kind: model.ActionGoto, PageID: "wifi"},
						},
					},
				},
			},
			{
				ID:    "done",
				Title: "第 4 步 · 设置完成",
				Body:  "流程已到达终点。\n\n收集器中仍是「待确认」的请求会单独显示，**不会被伪装成已完成**；请在右侧请求收集器模拟设备确认或驳回。",
				Buttons: []model.Button{
					{
						ID: "b_done_finish", Label: "完成并记录", Style: "primary",
						Actions: []model.Action{
							{ID: "a_done_set", Kind: model.ActionSet, VarID: "finished", Value: true},
							{ID: "a_done_req", Kind: model.ActionRequest, Command: "device.finalize", Detail: "LAMP-07 配网完成"},
						},
					},
					{
						ID: "b_replay_flow", Label: "回到欢迎页再走一遍", Style: "ghost",
						Actions: []model.Action{
							{ID: "a_replay_reset", Kind: model.ActionSet, VarID: "finished", Value: false},
							{ID: "a_replay_goto", Kind: model.ActionGoto, PageID: "welcome"},
						},
					},
				},
			},
		},
	}
}

// SeedIfEmpty installs the demo flow and a recorded playback when the store
// has no flows yet.
func SeedIfEmpty(st *store.Store) error {
	if _, ok := st.GetFlow(store.DemoFlowID()); ok {
		return nil
	}
	// Also avoid seeding when the user already has any flows.
	if len(st.ListFlows()) > 0 {
		return nil
	}
	f := DemoFlow()
	if _, err := st.UpsertFlow(f); err != nil {
		return fmt.Errorf("写入示例流程失败：%w", err)
	}
	sess, err := st.CreateSession(store.DemoFlowID(), "示例播放 · 智能台灯配网")
	if err != nil {
		return err
	}
	plays := []store.PlayRequest{
		{ButtonID: "b_start"},
		{ButtonID: "b_scan"},
		{ButtonID: "b_connect"},
		{ButtonID: "b_wifi_submit"},
	}
	var pendingID string
	for _, pr := range plays {
		step, reqs, dup, err := st.Play(sess.ID, pr)
		if err != nil {
			return fmt.Errorf("种子播放 %s 失败：%w", pr.ButtonID, err)
		}
		if dup {
			return fmt.Errorf("种子播放出现重复 nonce（不应发生）")
		}
		for _, r := range reqs {
			switch r.Command {
			case "device.scan", "device.connect":
				if _, _, err := st.SetRequestStatus(r.ID, model.ReqConfirmed, "本地收集器模拟设备应答：成功"); err != nil {
					return err
				}
			case "device.configure":
				pendingID = r.ID
			}
		}
		_ = step
	}
	if pendingID == "" {
		// b_wifi_submit always emits device.configure; keep a reference so the
		// seed state is explicit.
	}
	return nil
}
