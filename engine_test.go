package main

import (
	"encoding/json"
	"reflect"
	"strings"
	"testing"
)

// ---------- 内置示例 ----------

func TestSeedProjectShape(t *testing.T) {
	p := SeedProject()
	if p.RootModuleID != "top" {
		t.Fatalf("root = %q, want top", p.RootModuleID)
	}
	top := p.Modules["top"]
	shared := p.Modules["shared"]
	if top == nil || shared == nil || p.Modules["eq"] == nil {
		t.Fatal("seed must contain top/shared/eq")
	}
	if len(top.Versions) != 2 {
		t.Fatalf("top versions = %d, want 2", len(top.Versions))
	}
	if len(shared.Versions) != 3 {
		t.Fatalf("shared versions = %d, want 3", len(shared.Versions))
	}
	// 落地草稿就是“一旧一新”示例。
	uOld := findInst(t, &top.Draft, "u_old")
	uNew := findInst(t, &top.Draft, "u_new")
	if uOld.ModuleID != "shared" || uOld.VersionID != "v1" {
		t.Fatalf("u_old binding = %s@%s, want shared@v1", uOld.ModuleID, uOld.VersionID)
	}
	if uNew.ModuleID != "shared" || uNew.VersionID != "v2" {
		t.Fatalf("u_new binding = %s@%s, want shared@v2", uNew.ModuleID, uNew.VersionID)
	}
	// top v1 中两个实例都绑旧版。
	v1 := top.Versions[0]
	for _, id := range []string{"u_old", "u_new"} {
		if got := findInst(t, &v1, id).VersionID; got != "v1" {
			t.Fatalf("top v1 %s bound %s, want v1", id, got)
		}
	}
	// 整个种子工程的可达闭包必须校验通过。
	for _, mid := range []string{"top", "shared", "eq"} {
		m := p.Modules[mid]
		if iss := ValidateClosure(p, mid, DraftID, &m.Draft); len(iss) != 0 {
			t.Fatalf("draft of %s invalid: %s", mid, issueSummary(iss))
		}
		for _, v := range m.Versions {
			if iss := ValidateClosure(p, mid, v.ID, nil); len(iss) != 0 {
				t.Fatalf("version %s@%s invalid: %s", mid, v.ID, issueSummary(iss))
			}
		}
	}
}

func TestSeedCompareCounterexample0001(t *testing.T) {
	p := SeedProject()
	res, iss := CompareVersions(p, "top", "v1", "v2")
	if len(iss) != 0 {
		t.Fatalf("compare issues: %s", issueSummary(iss))
	}
	if res.Equivalent {
		t.Fatal("top v1 vs v2 must be non-equivalent")
	}
	if got, want := res.InputOrder, []string{"in_a", "in_b", "in_c", "in_d"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("input order = %v, want %v", got, want)
	}
	if got, want := res.OutputOrder, []string{"out_new", "out_old"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("output order = %v, want %v", got, want)
	}
	ce := res.Counterexample
	if ce == nil || ce.Vector != "0001" {
		t.Fatalf("counterexample = %+v, want vector 0001", ce)
	}
	wantAssign := map[string]int{"in_a": 0, "in_b": 0, "in_c": 0, "in_d": 1}
	if !reflect.DeepEqual(ce.Assignment, wantAssign) {
		t.Fatalf("assignment = %v, want %v", ce.Assignment, wantAssign)
	}
	if res.Checked != 2 { // mask=1 是第 2 组（含反例）
		t.Fatalf("checked = %d, want 2", res.Checked)
	}
	fd := res.FirstDiff
	if fd == nil || fd.OutputID != "out_new" {
		t.Fatalf("first diff output = %+v, want out_new", fd)
	}
	if fd.ValueA != 0 || fd.ValueB != 1 {
		t.Fatalf("out_new values A=%d B=%d, want 0/1", fd.ValueA, fd.ValueB)
	}
	// 层级路径必须经过 u_new 与共享子模块的 sg_core，且两侧门类型 AND/XOR。
	pathIDs := []string{}
	var gateA, gateB, bindA, bindB string
	for _, s := range fd.Path.Steps {
		pathIDs = append(pathIDs, s.NodeID)
		if s.NodeID == "sg_core" {
			gateA, gateB = s.GateKindA, s.GateKindB
		}
		if s.NodeID == "u_new" {
			bindA, bindB = s.BindingA, s.BindingB
		}
	}
	if !contains(pathIDs, "out_new") || !contains(pathIDs, "u_new") || !contains(pathIDs, "sp_y") || !contains(pathIDs, "sg_core") {
		t.Fatalf("path %v missing expected hierarchical nodes", pathIDs)
	}
	if gateA != "AND" || gateB != "XOR" {
		t.Fatalf("gate kinds along path = %s/%s, want AND/XOR", gateA, gateB)
	}
	if bindA != "shared@v1" || bindB != "shared@v2" {
		t.Fatalf("instance bindings = %s/%s, want shared@v1/shared@v2", bindA, bindB)
	}
	if fd.Path.Divergent.ValueA != 0 || fd.Path.Divergent.ValueB != 1 {
		t.Fatalf("divergent node values = %d/%d", fd.Path.Divergent.ValueA, fd.Path.Divergent.ValueB)
	}
}

func TestSeedEquivalentDeMorgan(t *testing.T) {
	p := SeedProject()
	res, iss := CompareVersions(p, "eq", "v1", "v2")
	if len(iss) != 0 {
		t.Fatalf("compare issues: %s", issueSummary(iss))
	}
	if !res.Equivalent {
		t.Fatalf("De Morgan pair must be equivalent; ce=%+v", res.Counterexample)
	}
	if res.Checked != 4 || res.Total != 4 {
		t.Fatalf("checked=%d total=%d, want 4/4", res.Checked, res.Total)
	}
}

// ---------- 字典序与 cases.json 的 normal 场景 ----------

func TestLexMinANDvsOR(t *testing.T) {
	p := andOrProject()
	res, iss := CompareVersions(p, "root", "v1", "v2")
	if len(iss) != 0 {
		t.Fatalf("issues: %s", issueSummary(iss))
	}
	if res.Equivalent {
		t.Fatal("AND vs OR must differ")
	}
	if res.Counterexample.Vector != "01" {
		t.Fatalf("vector = %q, want 01", res.Counterexample.Vector)
	}
	if res.FirstDiff.ValueA != 0 || res.FirstDiff.ValueB != 1 {
		t.Fatalf("values old/new = %d/%d, want 0/1", res.FirstDiff.ValueA, res.FirstDiff.ValueB)
	}
	if res.FirstDiff.OutputID != "y" {
		t.Fatalf("output = %q, want y", res.FirstDiff.OutputID)
	}
}

func TestLexOrderWithThreeIDs(t *testing.T) {
	// 输入 ID 排序为 i0<i1<i2；AND 三输入(两级 AND) vs OR 三输入(两级 OR)，
	// 字典序最小差异向量应为 001（只有最大 ID 的端口为 1）。
	p := &Project{RootModuleID: "root", Modules: map[string]*Module{}}
	m := &Module{ID: "root", Name: "r", Seq: 2}
	ports := []Port{{ID: "i0", Name: "0", Dir: "in"}, {ID: "i1", Name: "1", Dir: "in"}, {ID: "i2", Name: "2", Dir: "in"}, {ID: "y", Name: "Y", Dir: "out"}}
	andV := Version{ID: "v1", Ports: ports, Gates: []Gate{
		{ID: "a1", Kind: KindAND, X: 200, Y: 100}, {ID: "a2", Kind: KindAND, X: 360, Y: 100},
	}, Wires: []Wire{
		{ID: "w1", From: PinRef{Node: "i0", Pin: "out"}, To: PinRef{Node: "a1", Pin: "in1"}},
		{ID: "w2", From: PinRef{Node: "i1", Pin: "out"}, To: PinRef{Node: "a1", Pin: "in2"}},
		{ID: "w3", From: PinRef{Node: "a1", Pin: "out"}, To: PinRef{Node: "a2", Pin: "in1"}},
		{ID: "w4", From: PinRef{Node: "i2", Pin: "out"}, To: PinRef{Node: "a2", Pin: "in2"}},
		{ID: "w5", From: PinRef{Node: "a2", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
	}}
	orV := Version{ID: "v2", Ports: ports, Gates: []Gate{
		{ID: "o1", Kind: KindOR, X: 200, Y: 100}, {ID: "o2", Kind: KindOR, X: 360, Y: 100},
	}, Wires: []Wire{
		{ID: "w1", From: PinRef{Node: "i0", Pin: "out"}, To: PinRef{Node: "o1", Pin: "in1"}},
		{ID: "w2", From: PinRef{Node: "i1", Pin: "out"}, To: PinRef{Node: "o1", Pin: "in2"}},
		{ID: "w3", From: PinRef{Node: "o1", Pin: "out"}, To: PinRef{Node: "o2", Pin: "in1"}},
		{ID: "w4", From: PinRef{Node: "i2", Pin: "out"}, To: PinRef{Node: "o2", Pin: "in2"}},
		{ID: "w5", From: PinRef{Node: "o2", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
	}}
	m.Versions = []Version{andV, orV}
	m.Draft = andV
	m.Draft.ID = DraftID
	p.Modules["root"] = m
	res, iss := CompareVersions(p, "root", "v1", "v2")
	if len(iss) != 0 {
		t.Fatalf("issues: %s", issueSummary(iss))
	}
	if res.Counterexample.Vector != "001" {
		t.Fatalf("vector = %q, want 001", res.Counterexample.Vector)
	}
}

func TestInterfaceMismatchRejected(t *testing.T) {
	p := andOrProject()
	m := p.Modules["root"]
	// 给 v2 增加一个输入端口（ID 集合不再完全相同）。
	m.Versions[1].Ports = append(m.Versions[1].Ports, Port{ID: "z", Name: "Z", Dir: DirIn})
	_, iss := CompareVersions(p, "root", "v1", "v2")
	if !hasCode(iss, "interface_mismatch") {
		t.Fatalf("want interface_mismatch, got %s", issueSummary(iss))
	}
}

// ---------- 换版事务：成功隔离 + 四类阻止 + 原子性 ----------

func TestSwitchSuccessOnlySelectedInstance(t *testing.T) {
	p := SeedProject()
	before := SeedProject() // 用于对比输入未被修改
	out, iss := ApplySwitch(SwitchRequest{Project: p, ModuleID: "top", InstanceID: "u_old", VersionID: "v2"})
	if len(iss) != 0 {
		t.Fatalf("switch should succeed: %s", issueSummary(iss))
	}
	if out == p {
		t.Fatal("ApplySwitch must return a new document")
	}
	old := findInst(t, &out.Modules["top"].Draft, "u_old")
	new := findInst(t, &out.Modules["top"].Draft, "u_new")
	if old.VersionID != "v2" {
		t.Fatalf("u_old after switch = %s, want v2", old.VersionID)
	}
	if new.VersionID != "v2" {
		t.Fatalf("u_new must remain v2 (seed draft already v2), got %s", new.VersionID)
	}
	// 输入文档保持原样（u_old 仍 v1）。
	if got := findInst(t, &p.Modules["top"].Draft, "u_old").VersionID; got != "v1" {
		t.Fatalf("input project mutated: u_old=%s", got)
	}
	if !reflect.DeepEqual(p, before) {
		t.Fatal("input project deep-equal seed before/after mismatch (map order irrelevant for DeepEqual)")
	}
	// 换版后求值：u_old 现在是 XOR，在 01 下输出 1。
	ev, err := Evaluate(out, "top", DraftID, map[string]int{"in_a": 0, "in_b": 1, "in_c": 0, "in_d": 0})
	if err != nil {
		t.Fatal(err)
	}
	if ev.Outputs["out_old"] != 1 {
		t.Fatalf("out_old after upgrade at 01 = %d, want 1 (XOR)", ev.Outputs["out_old"])
	}
}

func TestSwitchBlockedPortDeletedAtomic(t *testing.T) {
	p := SeedProject()
	origJSON, _ := json.Marshal(p)
	out, iss := ApplySwitch(SwitchRequest{Project: p, ModuleID: "top", InstanceID: "u_old", VersionID: "v3"})
	if out != p {
		t.Fatal("failure must return the original document pointer")
	}
	if !hasCode(iss, "port_deleted") {
		t.Fatalf("want port_deleted, got %s", issueSummary(iss))
	}
	afterJSON, _ := json.Marshal(p)
	if string(origJSON) != string(afterJSON) {
		t.Fatal("input document was mutated by failed switch")
	}
	uOld := findInst(t, &p.Modules["top"].Draft, "u_old")
	if uOld.VersionID != "v1" {
		t.Fatalf("u_old binding changed to %s despite rejection", uOld.VersionID)
	}
	// 到 sp_b 的连线必须保留。
	foundWire := false
	for _, w := range p.Modules["top"].Draft.Wires {
		if w.To.Node == "u_old" && w.To.Pin == "sp_b" {
			foundWire = true
		}
	}
	if !foundWire {
		t.Fatal("wire to deleted port sp_b was not preserved")
	}
}

func TestSwitchBlockedDirectionMismatch(t *testing.T) {
	p := buildDirectionFlipProject()
	_, iss := ApplySwitch(SwitchRequest{Project: p, ModuleID: "top", InstanceID: "x", VersionID: "v2"})
	if !hasCode(iss, "direction_mismatch") {
		t.Fatalf("want direction_mismatch, got %s", issueSummary(iss))
	}
	x := findInst(t, &p.Modules["top"].Draft, "x")
	if x.VersionID != "v1" {
		t.Fatalf("binding changed to %s", x.VersionID)
	}
}

func TestSwitchBlockedDanglingNewInput(t *testing.T) {
	p := buildNewInputProject()
	_, iss := ApplySwitch(SwitchRequest{Project: p, ModuleID: "top", InstanceID: "x", VersionID: "v2"})
	if !hasCode(iss, "dangling_input") {
		t.Fatalf("want dangling_input, got %s", issueSummary(iss))
	}
	x := findInst(t, &p.Modules["top"].Draft, "x")
	if x.VersionID != "v1" {
		t.Fatalf("binding changed to %s", x.VersionID)
	}
}

func TestSwitchBlockedInternalCycle(t *testing.T) {
	p := buildCyclicContainerProject()
	_, iss := ApplySwitch(SwitchRequest{Project: p, ModuleID: "root", InstanceID: "x", VersionID: "v2"})
	if !hasCode(iss, "cycle") {
		t.Fatalf("want cycle, got %s", issueSummary(iss))
	}
}

func TestHierarchyDependencyCycleDetectedBeforeExpand(t *testing.T) {
	p := buildHierarchyCycleProject()
	dag := BuildVersionDAG(p, "", nil)
	iss := dag.CheckAcyclic()
	if !hasCode(iss, "cycle") {
		t.Fatalf("dependency DAG should report cycle, got %s", issueSummary(iss))
	}
	// Compare 必须以 issue 返回，而不是递归耗尽栈。
	_, ciss := CompareVersions(p, "a", "v1", "v1")
	if !hasCode(ciss, "cycle") {
		t.Fatalf("compare on cyclic hierarchy should return cycle issue, got %s", issueSummary(ciss))
	}
}

func TestCommitRejectsInvalidDraftAndAppendsVersion(t *testing.T) {
	p := SeedProject()
	// 制造悬空输入：删掉 u_new 的一条输入线。
	d := &p.Modules["top"].Draft
	d.Wires = filterWires(d.Wires, func(w Wire) bool { return !(w.To.Node == "u_new" && w.To.Pin == "sp_b") })
	out, iss := CommitDraft(p, "top", "bad")
	if len(iss) == 0 {
		t.Fatal("commit with dangling input must fail")
	}
	if out != p {
		t.Fatal("failed commit must return original project")
	}
	if len(p.Modules["top"].Versions) != 2 {
		t.Fatalf("versions changed after failed commit: %d", len(p.Modules["top"].Versions))
	}
	// 修复后提交成功，版本号递增且旧版本不变。
	d.Wires = append(d.Wires, Wire{ID: "tw5", From: PinRef{Node: "in_d", Pin: "out"}, To: PinRef{Node: "u_new", Pin: "sp_b"}})
	out2, iss2 := CommitDraft(p, "top", "第三个版本")
	if len(iss2) != 0 {
		t.Fatalf("valid commit failed: %s", issueSummary(iss2))
	}
	if len(out2.Modules["top"].Versions) != 3 {
		t.Fatalf("versions = %d, want 3", len(out2.Modules["top"].Versions))
	}
	if out2.Modules["top"].Versions[2].ID != "v3" {
		t.Fatalf("new version id = %s, want v3", out2.Modules["top"].Versions[2].ID)
	}
	// 旧 v2 快照内容不被改写。
	if findInst(t, &out2.Modules["top"].Versions[1], "u_new").VersionID != "v2" {
		t.Fatal("immutable old version was modified")
	}
}

func TestRootInputLimit12(t *testing.T) {
	p := SeedProject()
	d := &p.Modules["top"].Draft
	for i := 0; i < 9; i++ { // 现有 4 个输入，加到 13
		d.Ports = append(d.Ports, Port{ID: "extra_" + string(rune('a'+i)), Name: "x", Dir: DirIn})
	}
	iss := ValidateClosure(p, "top", DraftID, d)
	if !hasCode(iss, "root_input_limit") {
		t.Fatalf("want root_input_limit, got %s", issueSummary(iss))
	}
}

// ---------- 排列无关性 ----------

func TestResultIndependentOfNodeArrangement(t *testing.T) {
	p1 := SeedProject()
	r1, iss := CompareVersions(p1, "top", "v1", "v2")
	if len(iss) != 0 {
		t.Fatal(issueSummary(iss))
	}
	p2 := SeedProject()
	shuffleArrangement(p2)
	r2, iss2 := CompareVersions(p2, "top", "v1", "v2")
	if len(iss2) != 0 {
		t.Fatal(issueSummary(iss2))
	}
	if r2.Counterexample.Vector != r1.Counterexample.Vector {
		t.Fatalf("vector changed with arrangement: %q vs %q", r1.Counterexample.Vector, r2.Counterexample.Vector)
	}
	if r2.FirstDiff.OutputID != r1.FirstDiff.OutputID {
		t.Fatal("first differing output changed with arrangement")
	}
	path1 := pathSignature(r1.FirstDiff.Path)
	path2 := pathSignature(r2.FirstDiff.Path)
	if path1 != path2 {
		t.Fatalf("path differs under arrangement:\n%s\nvs\n%s", path1, path2)
	}
	// 求值结果也必须一致。
	assign := map[string]int{"in_a": 0, "in_b": 0, "in_c": 0, "in_d": 1}
	e1, _ := Evaluate(p1, "top", "v2", assign)
	e2, _ := Evaluate(p2, "top", "v2", assign)
	if !reflect.DeepEqual(e1.Outputs, e2.Outputs) {
		t.Fatalf("outputs differ after shuffle: %v vs %v", e1.Outputs, e2.Outputs)
	}
}

// ---------- HTTP 路由端到端（ResponseRecorder，不绑定端口） ----------

func TestHTTPEndpoints(t *testing.T) {
	srv := NewServer(NewStore(t.TempDir()))
	h := srv.Handler()

	// 静态首页与脚本
	indexRec := serveGET(t, h, "/")
	if !strings.Contains(indexRec.Body.String(), "层级布尔模块编辑器") {
		t.Fatal("index page not served")
	}
	if !strings.Contains(indexRec.Body.String(), "/app.js") {
		t.Fatal("app.js reference missing")
	}
	jsRec := serveGET(t, h, "/app.js")
	if !strings.Contains(jsRec.Body.String(), "runCompare") {
		t.Fatal("app.js not served")
	}
	// 前端必须使用 Go JSON tag 的小写契约（rootModuleId / node / pin / cone 小写字段）。
	js := jsRec.Body.String()
	if !strings.Contains(js, "P.rootModuleId") {
		t.Fatal("app.js must read the Go JSON field rootModuleId")
	}
	if strings.Contains(js, "P.rootModuleID") || strings.Contains(js, "c.NodeKind") {
		t.Fatal("app.js contains stale uppercase JSON field access")
	}
	cssRec := serveGET(t, h, "/styles.css")
	if !strings.Contains(cssRec.Body.String(), "path-chain") {
		t.Fatal("styles.css not served")
	}

	// compare
	cmpReq := map[string]any{"project": SeedProject(), "moduleId": "top", "a": "v1", "b": "v2"}
	var cmpResp struct {
		OK     bool           `json:"ok"`
		Result *CompareResult `json:"result"`
		Issues []Issue        `json:"issues"`
	}
	decodeRec(t, servePOSTJSON(t, h, "/api/compare", cmpReq), &cmpResp)
	if !cmpResp.OK || cmpResp.Result == nil || cmpResp.Result.Counterexample.Vector != "0001" {
		t.Fatalf("http compare bad: ok=%v issues=%v", cmpResp.OK, issueSummary(cmpResp.Issues))
	}

	// switch 失败（删除端口）
	swBad := map[string]any{"project": SeedProject(), "moduleId": "top", "instanceId": "u_old", "versionId": "v3"}
	var swResp struct {
		OK      bool     `json:"ok"`
		Issues  []Issue  `json:"issues"`
		Project *Project `json:"project"`
	}
	decodeRec(t, servePOSTJSON(t, h, "/api/switch", swBad), &swResp)
	if swResp.OK || !hasCode(swResp.Issues, "port_deleted") {
		t.Fatalf("http switch should reject: %+v", swResp)
	}

	// switch 成功（u_old -> v2）
	swOk := map[string]any{"project": SeedProject(), "moduleId": "top", "instanceId": "u_old", "versionId": "v2"}
	var swOkResp struct {
		OK      bool     `json:"ok"`
		Project *Project `json:"project"`
		Issues  []Issue  `json:"issues"`
	}
	decodeRec(t, servePOSTJSON(t, h, "/api/switch", swOk), &swOkResp)
	if !swOkResp.OK || swOkResp.Project == nil {
		t.Fatalf("http switch should succeed: ok=%v issues=%v", swOkResp.OK, issueSummary(swOkResp.Issues))
	}
	if findInst(t, &swOkResp.Project.Modules["top"].Draft, "u_old").VersionID != "v2" {
		t.Fatal("http switch did not update binding")
	}

	// evaluate
	evReq := map[string]any{"project": SeedProject(), "moduleId": "top", "versionId": "draft",
		"inputs": map[string]int{"in_a": 0, "in_b": 1, "in_c": 0, "in_d": 1}}
	var evResp struct {
		OK      bool           `json:"ok"`
		Outputs map[string]int `json:"outputs"`
		Error   string         `json:"error"`
	}
	decodeRec(t, servePOSTJSON(t, h, "/api/evaluate", evReq), &evResp)
	if !evResp.OK || evResp.Outputs["out_old"] != 0 || evResp.Outputs["out_new"] != 1 {
		t.Fatalf("http evaluate bad: %+v err=%s", evResp.Outputs, evResp.Error)
	}

	// project GET 返回种子
	var got Project
	decodeRec(t, serveGET(t, h, "/api/project"), &got)
	if got.RootModuleID != "top" {
		t.Fatalf("GET /api/project root=%q", got.RootModuleID)
	}
}

// ---------- 测试辅助 ----------

func findInst(t *testing.T, v *Version, id string) *Instance {
	t.Helper()
	for i := range v.Instances {
		if v.Instances[i].ID == id {
			return &v.Instances[i]
		}
	}
	t.Fatalf("instance %q not found in %s", id, v.ID)
	return nil
}

func contains(xs []string, x string) bool {
	for _, y := range xs {
		if y == x {
			return true
		}
	}
	return false
}

func hasCode(iss []Issue, code string) bool {
	for _, i := range iss {
		if i.Code == code {
			return true
		}
	}
	return false
}

func issueSummary(iss []Issue) string {
	parts := make([]string, 0, len(iss))
	for _, i := range iss {
		parts = append(parts, i.Code+": "+i.Message)
	}
	return strings.Join(parts, "; ")
}

func filterWires(ws []Wire, f func(Wire) bool) []Wire {
	out := []Wire{}
	for _, w := range ws {
		if f(w) {
			out = append(out, w)
		}
	}
	return out
}

func pathSignature(p *DiffPath) string {
	var b strings.Builder
	for _, s := range p.Steps {
		b.WriteString(s.Kind + ":" + s.NodeID + "(" + s.GateKindA + "/" + s.GateKindB + "," + s.BindingA + "/" + s.BindingB + ")\n")
	}
	b.WriteString("DIV " + string(rune('0'+p.Divergent.ValueA)) + "/" + string(rune('0'+p.Divergent.ValueB)))
	return b.String()
}

// shuffleArrangement 打乱切片顺序并改写坐标，模拟编辑器节点排列变化。
func shuffleArrangement(p *Project) {
	for _, m := range p.Modules {
		shufflePorts(m.Draft.Ports)
		shuffleGates(m.Draft.Gates)
		shuffleInsts(m.Draft.Instances)
		shuffleWires(m.Draft.Wires)
		for i := range m.Versions {
			shufflePorts(m.Versions[i].Ports)
			shuffleGates(m.Versions[i].Gates)
			shuffleInsts(m.Versions[i].Instances)
			shuffleWires(m.Versions[i].Wires)
		}
	}
}

func shufflePorts(ps []Port) {
	for i := len(ps) - 1; i > 0; i-- { j := (i*7 + 3) % (i + 1); ps[i], ps[j] = ps[j], ps[i] }
}
func shuffleGates(gs []Gate) {
	for i := range gs {
		gs[i].X += float64((i*53)%170 - 80)
		gs[i].Y += float64((i*97)%130 - 60)
	}
	for i := len(gs) - 1; i > 0; i-- { j := (i*11 + 5) % (i + 1); gs[i], gs[j] = gs[j], gs[i] }
}
func shuffleInsts(is []Instance) {
	for i := range is {
		is[i].X += float64((i*71)%200 - 100)
		is[i].Y += float64((i*37)%160 - 70)
	}
	for i := len(is) - 1; i > 0; i-- { j := (i*13 + 1) % (i + 1); is[i], is[j] = is[j], is[i] }
}
func shuffleWires(ws []Wire) {
	for i := len(ws) - 1; i > 0; i-- { j := (i*17 + 9) % (i + 1); ws[i], ws[j] = ws[j], ws[i] }
}

// andOrProject 构造 cases.json normal 场景：root v1 = a AND b，v2 = a OR b。
func andOrProject() *Project {
	p := &Project{RootModuleID: "root", Modules: map[string]*Module{}}
	ports := []Port{{ID: "a", Name: "A", Dir: DirIn}, {ID: "b", Name: "B", Dir: DirIn}, {ID: "y", Name: "Y", Dir: DirOut}}
	m := &Module{ID: "root", Name: "AND_OR", Seq: 2}
	m.Versions = []Version{
		{ID: "v1", Label: "AND", Ports: ports, Gates: []Gate{{ID: "g", Kind: KindAND, X: 240, Y: 120}}, Wires: []Wire{
			{ID: "w1", From: PinRef{Node: "a", Pin: "out"}, To: PinRef{Node: "g", Pin: "in1"}},
			{ID: "w2", From: PinRef{Node: "b", Pin: "out"}, To: PinRef{Node: "g", Pin: "in2"}},
			{ID: "w3", From: PinRef{Node: "g", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
		}},
		{ID: "v2", Label: "OR", Ports: ports, Gates: []Gate{{ID: "g", Kind: KindOR, X: 240, Y: 120}}, Wires: []Wire{
			{ID: "w1", From: PinRef{Node: "a", Pin: "out"}, To: PinRef{Node: "g", Pin: "in1"}},
			{ID: "w2", From: PinRef{Node: "b", Pin: "out"}, To: PinRef{Node: "g", Pin: "in2"}},
			{ID: "w3", From: PinRef{Node: "g", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
		}},
	}
	m.Draft = m.Versions[1]
	m.Draft.ID = DraftID
	p.Modules["root"] = m
	return p
}

// buildDirectionFlipProject：m@v1 端口 p 为输入，m@v2 把 p 改成输出。
func buildDirectionFlipProject() *Project {
	p := &Project{RootModuleID: "top", Modules: map[string]*Module{}}
	m := &Module{ID: "m", Name: "m", Seq: 2}
	m.Versions = []Version{
		{ID: "v1", Ports: []Port{{ID: "p", Name: "p", Dir: DirIn}, {ID: "y", Name: "y", Dir: DirOut}},
			Gates: []Gate{{ID: "g", Kind: KindNOT, X: 200, Y: 100}},
			Wires: []Wire{
				{ID: "w1", From: PinRef{Node: "p", Pin: "out"}, To: PinRef{Node: "g", Pin: "in"}},
				{ID: "w2", From: PinRef{Node: "g", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
			}},
		{ID: "v2", Ports: []Port{{ID: "p", Name: "p", Dir: DirOut}, {ID: "y", Name: "y", Dir: DirIn}},
			Gates: []Gate{{ID: "g", Kind: KindNOT, X: 200, Y: 100}},
			Wires: []Wire{
				{ID: "w1", From: PinRef{Node: "y", Pin: "out"}, To: PinRef{Node: "g", Pin: "in"}},
				{ID: "w2", From: PinRef{Node: "g", Pin: "out"}, To: PinRef{Node: "p", Pin: "in"}},
			}},
	}
	p.Modules["m"] = m
	top := &Module{ID: "top", Name: "top", Seq: 0}
	top.Draft = Version{ID: DraftID, Ports: []Port{
		{ID: "rp", Name: "rp", Dir: DirIn}, {ID: "yt", Name: "yt", Dir: DirOut},
	}, Instances: []Instance{{ID: "x", ModuleID: "m", VersionID: "v1", X: 260, Y: 120}},
		Wires: []Wire{
			{ID: "t1", From: PinRef{Node: "rp", Pin: "out"}, To: PinRef{Node: "x", Pin: "p"}},
			{ID: "t2", From: PinRef{Node: "x", Pin: "y"}, To: PinRef{Node: "yt", Pin: "in"}},
		}}
	p.Modules["top"] = top
	return p
}

// buildNewInputProject：m@v2 新增输入端口 q（现有连线只接了 p）。
func buildNewInputProject() *Project {
	p := &Project{RootModuleID: "top", Modules: map[string]*Module{}}
	m := &Module{ID: "m", Name: "m", Seq: 2}
	m.Versions = []Version{
		{ID: "v1", Ports: []Port{{ID: "p", Name: "p", Dir: DirIn}, {ID: "y", Name: "y", Dir: DirOut}},
			Gates: []Gate{{ID: "g", Kind: KindNOT, X: 200, Y: 100}},
			Wires: []Wire{
				{ID: "w1", From: PinRef{Node: "p", Pin: "out"}, To: PinRef{Node: "g", Pin: "in"}},
				{ID: "w2", From: PinRef{Node: "g", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
			}},
		{ID: "v2", Ports: []Port{{ID: "p", Name: "p", Dir: DirIn}, {ID: "q", Name: "q", Dir: DirIn}, {ID: "y", Name: "y", Dir: DirOut}},
			Gates: []Gate{{ID: "g", Kind: KindAND, X: 200, Y: 100}},
			Wires: []Wire{
				{ID: "w1", From: PinRef{Node: "p", Pin: "out"}, To: PinRef{Node: "g", Pin: "in1"}},
				{ID: "w2", From: PinRef{Node: "q", Pin: "out"}, To: PinRef{Node: "g", Pin: "in2"}},
				{ID: "w3", From: PinRef{Node: "g", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
			}},
	}
	p.Modules["m"] = m
	top := &Module{ID: "top", Name: "top", Seq: 0}
	top.Draft = Version{ID: DraftID, Ports: []Port{
		{ID: "rp", Name: "rp", Dir: DirIn}, {ID: "yt", Name: "yt", Dir: DirOut},
	}, Instances: []Instance{{ID: "x", ModuleID: "m", VersionID: "v1", X: 260, Y: 120}},
		Wires: []Wire{
			{ID: "t1", From: PinRef{Node: "rp", Pin: "out"}, To: PinRef{Node: "x", Pin: "p"}},
			{ID: "t2", From: PinRef{Node: "x", Pin: "y"}, To: PinRef{Node: "yt", Pin: "in"}},
		}}
	p.Modules["top"] = top
	return p
}

// buildCyclicContainerProject：top 草稿里 x@m@v2 本身合法，但 top 有一条门自环，
// 使候选闭包校验报 cycle。
func buildCyclicContainerProject() *Project {
	p := andOrProject() // root 模块即容器，含门 g
	// 把 root 改名为 top 语义不必要；这里直接在 root 草稿制造自环并放一个实例换版场景。
	m := &Module{ID: "m", Name: "m", Seq: 1}
	m.Versions = []Version{{ID: "v1", Ports: []Port{{ID: "p", Name: "p", Dir: DirIn}, {ID: "y", Name: "y", Dir: DirOut}},
		Gates: []Gate{{ID: "mg", Kind: KindNOT, X: 200, Y: 100}},
		Wires: []Wire{
			{ID: "mw1", From: PinRef{Node: "p", Pin: "out"}, To: PinRef{Node: "mg", Pin: "in"}},
			{ID: "mw2", From: PinRef{Node: "mg", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
		}}}
	p.Modules["m"] = m
	r := p.Modules["root"]
	r.Draft.Instances = append(r.Draft.Instances, Instance{ID: "x", ModuleID: "m", VersionID: "v1", X: 400, Y: 200})
	r.Draft.Ports = append(r.Draft.Ports, Port{ID: "rp", Name: "rp", Dir: DirIn}, Port{ID: "ry", Name: "ry", Dir: DirOut})
	r.Draft.Wires = append(r.Draft.Wires,
		Wire{ID: "x1", From: PinRef{Node: "rp", Pin: "out"}, To: PinRef{Node: "x", Pin: "p"}},
		Wire{ID: "x2", From: PinRef{Node: "x", Pin: "y"}, To: PinRef{Node: "ry", Pin: "in"}},
		// 自环：g.out -> g.in1（AND 的 in1），形成组合环。
		Wire{ID: "loop", From: PinRef{Node: "g", Pin: "out"}, To: PinRef{Node: "g", Pin: "in1"}},
	)
	// v2 目标版本与 v1 端口兼容（仅门类型变化），换版本身兼容，但全局环必须拦截。
	m.Versions = append(m.Versions, Version{ID: "v2", Ports: []Port{{ID: "p", Name: "p", Dir: DirIn}, {ID: "y", Name: "y", Dir: DirOut}},
		Gates: []Gate{{ID: "mg", Kind: KindXOR, X: 200, Y: 100}, {ID: "mg2", Kind: KindAND, X: 320, Y: 100}},
		Wires: []Wire{
			{ID: "mw1", From: PinRef{Node: "p", Pin: "out"}, To: PinRef{Node: "mg", Pin: "in1"}},
			{ID: "mw1b", From: PinRef{Node: "p", Pin: "out"}, To: PinRef{Node: "mg", Pin: "in2"}},
			{ID: "mw2", From: PinRef{Node: "mg", Pin: "out"}, To: PinRef{Node: "mg2", Pin: "in1"}},
			{ID: "mw2b", From: PinRef{Node: "p", Pin: "out"}, To: PinRef{Node: "mg2", Pin: "in2"}},
			{ID: "mw3", From: PinRef{Node: "mg2", Pin: "out"}, To: PinRef{Node: "y", Pin: "in"}},
		}})
	return p
}

// buildHierarchyCycleProject：a@v1 实例化 b@v1，b@v1 又实例化 a@v1。
func buildHierarchyCycleProject() *Project {
	p := &Project{RootModuleID: "a", Modules: map[string]*Module{}}
	a := &Module{ID: "a", Name: "a", Seq: 1}
	a.Versions = []Version{{ID: "v1", Ports: []Port{{ID: "ai", Name: "ai", Dir: DirIn}, {ID: "ao", Name: "ao", Dir: DirOut}},
		Instances: []Instance{{ID: "b1", ModuleID: "b", VersionID: "v1", X: 200, Y: 100}},
		Wires: []Wire{
			{ID: "a1", From: PinRef{Node: "ai", Pin: "out"}, To: PinRef{Node: "b1", Pin: "bi"}},
			{ID: "a2", From: PinRef{Node: "b1", Pin: "bo"}, To: PinRef{Node: "ao", Pin: "in"}},
		}}}
	b := &Module{ID: "b", Name: "b", Seq: 1}
	b.Versions = []Version{{ID: "v1", Ports: []Port{{ID: "bi", Name: "bi", Dir: DirIn}, {ID: "bo", Name: "bo", Dir: DirOut}},
		Instances: []Instance{{ID: "a1", ModuleID: "a", VersionID: "v1", X: 200, Y: 100}},
		Wires: []Wire{
			{ID: "b1", From: PinRef{Node: "bi", Pin: "out"}, To: PinRef{Node: "a1", Pin: "ai"}},
			{ID: "b2", From: PinRef{Node: "a1", Pin: "ao"}, To: PinRef{Node: "bo", Pin: "in"}},
		}}}
	p.Modules["a"] = a
	p.Modules["b"] = b
	return p
}
