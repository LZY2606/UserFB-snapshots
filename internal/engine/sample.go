package engine

import (
	"protocast/internal/model"
)

// DeletePrototype removes a design from the store.
func (e *Engine) DeletePrototype(id string) error {
	return e.store.DeletePrototype(id)
}

// SamplePrototype builds the built-in offline demo: a simulated device setup
// wizard exercising ordered assignments, guarded jumps (evaluated before the
// jump action) and simulated device requests. It is not real device control.
func SamplePrototype() *model.Prototype {
	return &model.Prototype{
		ID:        "demo-device-setup",
		Name:      "设备设置向导（离线演示）",
		StartPage: "welcome",
		Variables: []model.Variable{
			{Name: "power", Type: model.Bool, Default: model.BoolValue(false)},
			{Name: "paired", Type: model.Bool, Default: model.BoolValue(false)},
			{Name: "retries", Type: model.Int, Default: model.IntValue(0)},
			{Name: "step", Type: model.Int, Default: model.IntValue(0)},
		},
		Pages: []model.Page{
			{
				ID:    "welcome",
				Title: "欢迎",
				Body:  "这是一个纯离线的交互原型，所有“设备请求”都只进入本地收集器，不会控制任何真实设备。",
				Buttons: []model.Button{
					{
						ID:    "start",
						Label: "开始设置",
						Actions: []model.Action{
							{Kind: model.ActionSet, Var: "step", Expr: "step+1"},
							// Guarded jump: condition is evaluated against the
							// variables before this jump; power is false here,
							// so the fallback jump is taken.
							{Kind: model.ActionJump, Target: "connect", Guard: "power==true"},
							{Kind: model.ActionJump, Target: "poweron"},
						},
					},
				},
			},
			{
				ID:    "poweron",
				Title: "第一步：通电",
				Body:  "模拟给设备上电。点击后会发出一条带唯一 ID 的模拟请求。",
				Buttons: []model.Button{
					{
						ID:    "power_on",
						Label: "模拟通电",
						Actions: []model.Action{
							{Kind: model.ActionSet, Var: "power", Expr: "true"},
							{Kind: model.ActionRequest, Request: "device.power_on"},
							{Kind: model.ActionJump, Target: "connect"},
						},
					},
				},
			},
			{
				ID:    "connect",
				Title: "第二步：配对连接",
				Body:  "可以多次重试，每次点击都会产生一条新的、带唯一 ID 的模拟请求。",
				Buttons: []model.Button{
					{
						ID:    "retry",
						Label: "重试连接",
						Actions: []model.Action{
							// Ordered assignment: retries grows by one per press.
							{Kind: model.ActionSet, Var: "retries", Expr: "retries+1"},
							{Kind: model.ActionRequest, Request: "device.connect"},
						},
					},
					{
						ID:    "finish",
						Label: "配对完成",
						Actions: []model.Action{
							{Kind: model.ActionSet, Var: "paired", Expr: "true"},
							// Guard sees the assignment above (same step, earlier
							// action) but is still evaluated before THIS jump.
							{Kind: model.ActionJump, Target: "done", Guard: "paired==true && power==true"},
							// Fallback when the device was never powered.
							{Kind: model.ActionJump, Target: "poweron"},
						},
					},
				},
			},
			{
				ID:    "done",
				Title: "设置完成",
				Body:  "流程结束。可重置后重新演示，或在历史树中回退、开新分支。",
				Buttons: []model.Button{
					{
						ID:    "reset",
						Label: "重置演示",
						Actions: []model.Action{
							{Kind: model.ActionSet, Var: "power", Expr: "false"},
							{Kind: model.ActionSet, Var: "paired", Expr: "false"},
							{Kind: model.ActionSet, Var: "retries", Expr: "0"},
							{Kind: model.ActionSet, Var: "step", Expr: "0"},
							{Kind: model.ActionJump, Target: "welcome"},
						},
					},
				},
			},
		},
	}
}

// SeedSample installs the built-in demo prototype and returns it.
func (e *Engine) SeedSample() (*model.Prototype, error) {
	p := SamplePrototype()
	if err := e.SavePrototype(p); err != nil {
		return nil, err
	}
	return p, nil
}
