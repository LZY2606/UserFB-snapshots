package main

// SeedProject 返回内置课程示例。所有构造函数每次返回全新文档，
// 因此测试、CLI 与服务器种子之间不会共享可变状态。
func SeedProject() *Project {
	p := &Project{
		RootModuleID: "top",
		Modules: map[string]*Module{
			"shared": seedShared(),
			"top":    seedTop(),
			"eq":     seedEquiv(),
		},
	}
	return NormalizeProject(p)
}

// NormalizeProject 保证所有版本的切片字段非 nil（JSON 中输出 [] 而非 null），
// 方便浏览器端与外部调用方直接遍历。
func NormalizeProject(p *Project) *Project {
	if p == nil {
		return nil
	}
	normVer := func(v *Version) {
		if v == nil {
			return
		}
		if v.Ports == nil {
			v.Ports = []Port{}
		}
		if v.Gates == nil {
			v.Gates = []Gate{}
		}
		if v.Instances == nil {
			v.Instances = []Instance{}
		}
		if v.Wires == nil {
			v.Wires = []Wire{}
		}
	}
	for _, m := range p.Modules {
		if m == nil {
			continue
		}
		normVer(&m.Draft)
		for i := range m.Versions {
			normVer(&m.Versions[i])
		}
	}
	return p
}

func sharedPortsAll() []Port {
	return []Port{
		{ID: "sp_a", Name: "A", Dir: DirIn},
		{ID: "sp_b", Name: "B", Dir: DirIn},
		{ID: "sp_y", Name: "Y", Dir: DirOut},
	}
}

func sharedWiresCore() []Wire {
	return []Wire{
		{ID: "sw1", From: PinRef{Node: "sp_a", Pin: "out"}, To: PinRef{Node: "sg_core", Pin: "in1"}},
		{ID: "sw2", From: PinRef{Node: "sp_b", Pin: "out"}, To: PinRef{Node: "sg_core", Pin: "in2"}},
		{ID: "sw3", From: PinRef{Node: "sg_core", Pin: "out"}, To: PinRef{Node: "sp_y", Pin: "in"}},
	}
}

// seedShared 是被两个顶层实例共享的子模块：
// v1=AND（旧版），v2=XOR（新版，端口 ID 完全稳定），
// v3=删除 sp_b 的破坏性版本（用于演示换版被原子阻止）。
func seedShared() *Module {
	v1 := Version{
		ID: "v1", Label: "v1 · 旧版 AND", Note: "Y = A AND B",
		Ports:  sharedPortsAll(),
		Gates:  []Gate{{ID: "sg_core", Kind: KindAND, X: 250, Y: 120}},
		Wires:  sharedWiresCore(),
	}
	v2 := Version{
		ID: "v2", Label: "v2 · 新版 XOR", Note: "端口 ID 与 v1 完全一致，Y = A XOR B",
		Ports:  sharedPortsAll(),
		Gates:  []Gate{{ID: "sg_core", Kind: KindXOR, X: 310, Y: 180}}, // 排列刻意不同
		Wires:  sharedWiresCore(),
	}
	v3 := Version{
		ID: "v3", Label: "v3 · 破坏性：删除 sp_b", Note: "删除稳定端口 sp_b；Y = NOT A，用于验证换版拦截",
		Ports: []Port{
			{ID: "sp_a", Name: "A", Dir: DirIn},
			{ID: "sp_y", Name: "Y", Dir: DirOut},
		},
		Gates: []Gate{{ID: "sg_not", Kind: KindNOT, X: 260, Y: 120}},
		Wires: []Wire{
			{ID: "sw1", From: PinRef{Node: "sp_a", Pin: "out"}, To: PinRef{Node: "sg_not", Pin: "in"}},
			{ID: "sw3", From: PinRef{Node: "sg_not", Pin: "out"}, To: PinRef{Node: "sp_y", Pin: "in"}},
		},
	}
	draft := CloneVersion(&v2)
	draft.ID = DraftID
	draft.Label = ""
	return &Module{
		ID: "shared", Name: "共享子模块 Shared", Seq: 3,
		Draft:    *draft,
		Versions: []Version{v1, v2, v3},
	}
}

func topPorts() []Port {
	return []Port{
		{ID: "in_a", Name: "旧实例 A0", Dir: DirIn},
		{ID: "in_b", Name: "旧实例 B0", Dir: DirIn},
		{ID: "in_c", Name: "新实例 A1", Dir: DirIn},
		{ID: "in_d", Name: "新实例 B1", Dir: DirIn},
		{ID: "out_old", Name: "旧输出(AND)", Dir: DirOut},
		{ID: "out_new", Name: "新输出(XOR)", Dir: DirOut},
	}
}

func topWires() []Wire {
	return []Wire{
		{ID: "tw1", From: PinRef{Node: "in_a", Pin: "out"}, To: PinRef{Node: "u_old", Pin: "sp_a"}},
		{ID: "tw2", From: PinRef{Node: "in_b", Pin: "out"}, To: PinRef{Node: "u_old", Pin: "sp_b"}},
		{ID: "tw3", From: PinRef{Node: "u_old", Pin: "sp_y"}, To: PinRef{Node: "out_old", Pin: "in"}},
		{ID: "tw4", From: PinRef{Node: "in_c", Pin: "out"}, To: PinRef{Node: "u_new", Pin: "sp_a"}},
		{ID: "tw5", From: PinRef{Node: "in_d", Pin: "out"}, To: PinRef{Node: "u_new", Pin: "sp_b"}},
		{ID: "tw6", From: PinRef{Node: "u_new", Pin: "sp_y"}, To: PinRef{Node: "out_new", Pin: "in"}},
	}
}

// topV1：修改前，两个实例都绑定 Shared@v1(AND)。
func topV1() Version {
	return Version{
		ID: "v1", Label: "v1 · 修改前（两实例均 Shared@v1）",
		Note:  "U_old 与 U_new 都绑定共享子模块旧版 AND",
		Ports: topPorts(),
		Instances: []Instance{
			{ID: "u_old", Label: "U_old · 旧实例", ModuleID: "shared", VersionID: "v1", X: 300, Y: 120},
			{ID: "u_new", Label: "U_new · 当时同版", ModuleID: "shared", VersionID: "v1", X: 300, Y: 420},
		},
		Wires: topWires(),
	}
}

// topV2：修改后，u_old 保留 Shared@v1，u_new 经原子换版绑定 Shared@v2。
func topV2() Version {
	return Version{
		ID: "v2", Label: "v2 · 修改后（一旧一新）",
		Note:  "仅 U_new 换绑 Shared@v2(XOR)；U_old 仍绑定 Shared@v1(AND)，未被主模块修改污染",
		Ports: topPorts(),
		Instances: []Instance{
			{ID: "u_old", Label: "U_old · 保留旧版 Shared@v1", ModuleID: "shared", VersionID: "v1", X: 330, Y: 150},
			{ID: "u_new", Label: "U_new · 已换新 Shared@v2", ModuleID: "shared", VersionID: "v2", X: 250, Y: 430},
		},
		Wires: topWires(),
	}
}

func seedTop() *Module {
	v1 := topV1()
	v2 := topV2()
	draft := CloneVersion(&v2)
	draft.ID = DraftID
	draft.Label = ""
	return &Module{
		ID: "top", Name: "顶层模块 Top（课程示例）", Seq: 2,
		Draft:    *draft,
		Versions: []Version{v1, v2},
	}
}

// seedEquiv 提供一对逻辑等价的根级练习版本：
// v1 = A AND B；v2 = NOT(NOT A OR NOT B)（德摩根），枚举 4 组应全部等价。
func seedEquiv() *Module {
	ports := []Port{
		{ID: "e_a", Name: "A", Dir: DirIn},
		{ID: "e_b", Name: "B", Dir: DirIn},
		{ID: "e_y", Name: "Y", Dir: DirOut},
	}
	v1 := Version{
		ID: "v1", Label: "v1 · 直接 AND", Note: "Y = A AND B",
		Ports: ports,
		Gates: []Gate{{ID: "eq_and", Kind: KindAND, X: 260, Y: 140}},
		Wires: []Wire{
			{ID: "ew1", From: PinRef{Node: "e_a", Pin: "out"}, To: PinRef{Node: "eq_and", Pin: "in1"}},
			{ID: "ew2", From: PinRef{Node: "e_b", Pin: "out"}, To: PinRef{Node: "eq_and", Pin: "in2"}},
			{ID: "ew3", From: PinRef{Node: "eq_and", Pin: "out"}, To: PinRef{Node: "e_y", Pin: "in"}},
		},
	}
	v2 := Version{
		ID: "v2", Label: "v2 · 德摩根展开", Note: "Y = NOT(NOT A OR NOT B)，与 v1 等价",
		Ports: ports,
		Gates: []Gate{
			{ID: "eq_na", Kind: KindNOT, X: 200, Y: 70},
			{ID: "eq_nb", Kind: KindNOT, X: 200, Y: 210},
			{ID: "eq_or", Kind: KindOR, X: 400, Y: 140},
			{ID: "eq_not", Kind: KindNOT, X: 560, Y: 140},
		},
		Wires: []Wire{
			{ID: "ew1", From: PinRef{Node: "e_a", Pin: "out"}, To: PinRef{Node: "eq_na", Pin: "in"}},
			{ID: "ew2", From: PinRef{Node: "e_b", Pin: "out"}, To: PinRef{Node: "eq_nb", Pin: "in"}},
			{ID: "ew4", From: PinRef{Node: "eq_na", Pin: "out"}, To: PinRef{Node: "eq_or", Pin: "in1"}},
			{ID: "ew5", From: PinRef{Node: "eq_nb", Pin: "out"}, To: PinRef{Node: "eq_or", Pin: "in2"}},
			{ID: "ew6", From: PinRef{Node: "eq_or", Pin: "out"}, To: PinRef{Node: "eq_not", Pin: "in"}},
			{ID: "ew7", From: PinRef{Node: "eq_not", Pin: "out"}, To: PinRef{Node: "e_y", Pin: "in"}},
		},
	}
	draft := CloneVersion(&v2)
	draft.ID = DraftID
	draft.Label = ""
	return &Module{
		ID: "eq", Name: "等价练习 Eq（德摩根）", Seq: 2,
		Draft:    *draft,
		Versions: []Version{v1, v2},
	}
}
