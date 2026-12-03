package packageurl

import (
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"sort"
	"strconv"
	"strings"
	"testing"

	"github.com/package-url/packageurl-go/task_support/taskcheck"
)

// ---------------------------------------------------------------------------
// Caller-supplied version comparison strategies. The library itself ships no
// version ordering: the release check registers the two strategies below and
// each rule references one by stable name.
// ---------------------------------------------------------------------------

// compareDottedNumeric is strategy "dotted": dot-separated non-negative integer
// segments compared numerically; missing trailing segments count as zero
// (so 1.2 == 1.2.0). Any non-numeric segment makes the version incomparable.
func compareDottedNumeric(a, b string) (int, error) {
	pa, err := parseDottedInts(a)
	if err != nil {
		return 0, err
	}
	pb, err := parseDottedInts(b)
	if err != nil {
		return 0, err
	}
	n := len(pa)
	if len(pb) > n {
		n = len(pb)
	}
	for i := 0; i < n; i++ {
		var x, y int
		if i < len(pa) {
			x = pa[i]
		}
		if i < len(pb) {
			y = pb[i]
		}
		if x != y {
			if x < y {
				return -1, nil
			}
			return 1, nil
		}
	}
	return 0, nil
}

func parseDottedInts(v string) ([]int, error) {
	if strings.TrimSpace(v) == "" {
		return nil, fmt.Errorf("empty version")
	}
	segments := strings.Split(v, ".")
	out := make([]int, 0, len(segments))
	for _, seg := range segments {
		if seg == "" {
			return nil, fmt.Errorf("empty dot-segment in version %q", v)
		}
		for _, r := range seg {
			if r < '0' || r > '9' {
				return nil, fmt.Errorf("non-numeric segment %q in version %q", seg, v)
			}
		}
		n, err := strconv.Atoi(seg)
		if err != nil {
			return nil, fmt.Errorf("segment %q out of range: %w", seg, err)
		}
		out = append(out, n)
	}
	return out, nil
}

type semverIdent struct {
	numeric bool
	num     int
	text    string
}

type semverVersion struct {
	major, minor, patch int
	hasPre              bool
	pre                 []semverIdent
}

// parseSemver parses a small strict SemVer-like version:
// MAJOR.MINOR.PATCH[-prerelease][+build].
func parseSemver(v string) (semverVersion, error) {
	if i := strings.IndexByte(v, '+'); i >= 0 {
		v = v[:i]
	}
	core, pre, hasPre := strings.Cut(v, "-")
	coreParts := strings.Split(core, ".")
	if len(coreParts) != 3 {
		return semverVersion{}, fmt.Errorf("semver core must be major.minor.patch: %q", v)
	}
	nums := make([]int, 3)
	for i, part := range coreParts {
		if part == "" {
			return semverVersion{}, fmt.Errorf("empty core segment in %q", v)
		}
		n, err := strconv.Atoi(part)
		if err != nil || n < 0 || (len(part) > 1 && part[0] == '0') {
			return semverVersion{}, fmt.Errorf("invalid numeric core segment %q in %q", part, v)
		}
		nums[i] = n
	}
	sv := semverVersion{major: nums[0], minor: nums[1], patch: nums[2], hasPre: hasPre}
	if hasPre {
		if pre == "" {
			return semverVersion{}, fmt.Errorf("empty prerelease in %q", v)
		}
		for _, id := range strings.Split(pre, ".") {
			if id == "" {
				return semverVersion{}, fmt.Errorf("empty prerelease identifier in %q", v)
			}
			ident := semverIdent{text: id}
			if n, err := strconv.Atoi(id); err == nil {
				if len(id) > 1 && id[0] == '0' {
					return semverVersion{}, fmt.Errorf("numeric prerelease identifier %q must not have leading zero", id)
				}
				ident.numeric, ident.num = true, n
			} else {
				for _, r := range id {
					if !(r >= '0' && r <= '9') && !(r >= 'a' && r <= 'z') && !(r >= 'A' && r <= 'Z') && r != '-' {
						return semverVersion{}, fmt.Errorf("invalid prerelease identifier %q in %q", id, v)
					}
				}
			}
			sv.pre = append(sv.pre, ident)
		}
	}
	return sv, nil
}

func compareInt(a, b int) int {
	if a < b {
		return -1
	}
	if a > b {
		return 1
	}
	return 0
}

// compareSemver is strategy "semver": numeric core ordering and SemVer
// prerelease precedence (a prerelease sorts before its release; numeric
// identifiers sort before alphanumeric ones).
func compareSemver(a, b string) (int, error) {
	va, err := parseSemver(a)
	if err != nil {
		return 0, err
	}
	vb, err := parseSemver(b)
	if err != nil {
		return 0, err
	}
	if c := compareInt(va.major, vb.major); c != 0 {
		return c, nil
	}
	if c := compareInt(va.minor, vb.minor); c != 0 {
		return c, nil
	}
	if c := compareInt(va.patch, vb.patch); c != 0 {
		return c, nil
	}
	switch {
	case va.hasPre && !vb.hasPre:
		return -1, nil
	case !va.hasPre && vb.hasPre:
		return 1, nil
	case !va.hasPre && !vb.hasPre:
		return 0, nil
	}
	n := len(va.pre)
	if len(vb.pre) < n {
		n = len(vb.pre)
	}
	for i := 0; i < n; i++ {
		ia, ib := va.pre[i], vb.pre[i]
		switch {
		case ia.numeric && ib.numeric:
			if c := compareInt(ia.num, ib.num); c != 0 {
				return c, nil
			}
		case ia.numeric && !ib.numeric:
			return -1, nil
		case !ia.numeric && ib.numeric:
			return 1, nil
		default:
			if c := strings.Compare(ia.text, ib.text); c != 0 {
				return c, nil
			}
		}
	}
	return compareInt(len(va.pre), len(vb.pre)), nil
}

func signOf(n int) int {
	switch {
	case n < 0:
		return -1
	case n > 0:
		return 1
	default:
		return 0
	}
}

// ---------------------------------------------------------------------------
// Result inspection helpers.
// ---------------------------------------------------------------------------

func testAdvisoryByID(rec *RecordResult, id string) *AdvisoryResult {
	for i := range rec.Advisories {
		if rec.Advisories[i].ID == id {
			return &rec.Advisories[i]
		}
	}
	return nil
}

func testRuleByID(adv *AdvisoryResult, id string) *RuleResult {
	for i := range adv.Rules {
		if adv.Rules[i].ID == id {
			return &adv.Rules[i]
		}
	}
	return nil
}

func testCheckByLabelPrefix(rr *RuleResult, prefix string) *ConditionCheck {
	for i := range rr.Checks {
		if strings.HasPrefix(rr.Checks[i].Label, prefix) {
			return &rr.Checks[i]
		}
	}
	return nil
}

func advisoryIDList(rec *RecordResult) []string {
	out := make([]string, 0, len(rec.Advisories))
	for _, adv := range rec.Advisories {
		out = append(out, adv.ID)
	}
	return out
}

func ruleIDList(adv *AdvisoryResult) []string {
	out := make([]string, 0, len(adv.Rules))
	for _, rule := range adv.Rules {
		out = append(out, rule.ID)
	}
	return out
}

// advisorySummary renders a deterministic, order-independent summary of an
// evaluation for duplicate-permutation comparisons.
func advisorySummary(ev *Evaluation) string {
	var b strings.Builder
	for _, rec := range ev.Records {
		fmt.Fprintf(&b, "record=%d state=%s notice=%q\n", rec.InputIndex, rec.State, rec.Notice)
		for _, adv := range rec.Advisories {
			fmt.Fprintf(&b, "  advisory=%s status=%s\n", adv.ID, adv.Status)
			for _, rule := range adv.Rules {
				fmt.Fprintf(&b, "    rule=%s verdict=%s reason=%s\n", rule.ID, rule.Verdict, rule.Reason)
			}
		}
	}
	return b.String()
}

func sortedMapKeys(m map[string]RuleVerdict) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

// ---------------------------------------------------------------------------
// TestAdvisory is the task registration required by task_support/README.md.
// It drives the real production entry point EvaluateAdvisories against one
// fixed local manifest and team-reviewed advisory fixtures, and asserts the
// required behavior through taskcheck.C.Check.
// ---------------------------------------------------------------------------

func TestAdvisory(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- 1. Fixed local offline installation manifest -----------------
		manifestPath := filepath.Join("testdata", "advisory", "manifest.txt")
		raw, err := os.ReadFile(manifestPath)
		c.Check(err == nil, "必须能读取固定本地清单 %s: %v", manifestPath, err)

		var manifestPURLs []string
		for _, line := range strings.Split(string(raw), "\n") {
			line = strings.TrimSpace(line)
			if line == "" || strings.HasPrefix(line, "#") {
				continue
			}
			manifestPURLs = append(manifestPURLs, line)
		}
		c.Check(len(manifestPURLs) == 15, "固定清单应包含 15 条安装记录，实际 %d", len(manifestPURLs))

		records := make([]InstallRecord, len(manifestPURLs))
		for i, purl := range manifestPURLs {
			records[i] = InstallRecord{PURL: purl, Ref: fmt.Sprintf("manifest-row-%02d", i)}
			// Every manifest PURL must go through the real FromString path.
			parsed, perr := FromString(purl)
			c.Check(perr == nil, "清单第 %d 条 PURL 必须可被 FromString 解析: %q: %v", i, purl, perr)
			c.Check(parsed.Name != "", "清单第 %d 条解析后必须有 name", i)
		}

		// ---- 2. The two caller-supplied comparator strategies -----------
		comparatorCases := []struct {
			name     string
			cmp      VersionComparator
			a, b     string
			wantSign int
			wantErr  bool
		}{
			{"dotted 按数值比较 1.10 > 1.9（不得字符串排序）", compareDottedNumeric, "1.10.0", "1.9.0", 1, false},
			{"dotted 缺省尾段视为 0：1.2 == 1.2.0", compareDottedNumeric, "1.2", "1.2.0", 0, false},
			{"dotted 先段数值序：1.4.2 < 1.5.0", compareDottedNumeric, "1.4.2", "1.5.0", -1, false},
			{"dotted 无法比较预发布版本 1.0.0-rc1", compareDottedNumeric, "1.0.0-rc1", "1.0.0", 0, true},
			{"semver 预发布低于正式版：1.0.0-rc1 < 1.0.0", compareSemver, "1.0.0-rc1", "1.0.0", -1, false},
			{"semver 数值段序：1.10.0 > 1.9.0", compareSemver, "1.10.0", "1.9.0", 1, false},
			{"semver 相等", compareSemver, "1.4.2", "1.4.2", 0, false},
			{"semver 拒绝非法核心版本", compareSemver, "not-a-version", "1.0.0", 0, true},
		}
		for _, tc := range comparatorCases {
			got, cmpErr := tc.cmp(tc.a, tc.b)
			if tc.wantErr {
				c.Check(cmpErr != nil, "比较器用例 %q 应返回错误", tc.name)
			} else {
				c.Check(cmpErr == nil, "比较器用例 %q 不应报错: %v", tc.name, cmpErr)
				c.Check(signOf(got) == tc.wantSign, "比较器用例 %q: Compare(%q,%q) 符号应为 %d，实际 %d",
					tc.name, tc.a, tc.b, tc.wantSign, signOf(got))
			}
		}

		registry := NewComparatorRegistry().
			Register("dotted", compareDottedNumeric).
			Register("semver", compareSemver)
		dottedCmp, dottedOK := registry.Lookup("dotted")
		semverCmp, semverOK := registry.Lookup("semver")
		c.Check(dottedOK && semverOK, "两个比较器策略都必须注册成功")
		_, missingOK := registry.Lookup("strategy-not-registered")
		c.Check(!missingOK, "未注册策略查找必须返回 false")

		// ---- 3. Identity normalization and qualifier-order reuse ---------
		// The advisory PURLs deliberately list qualifiers in a different
		// order (and one carries extra qualifiers).
		advAcme := Advisory{
			ID:   "ADV-2026-001",
			PURL: "pkg:generic/acme-lib?arch=amd64&channel=stable&reviewed=yes",
			Rules: []Rule{
				// Rules are supplied out of stable-number order on purpose.
				{
					ID:         "R3",
					Comparator: "semver",
					Upper:      &VersionEndpoint{Version: "1.5.0", Inclusive: false},
					Qualifiers: []QualifierCondition{{Key: "channel", Value: "stable"}},
				},
				{
					ID:         "R1",
					Comparator: "dotted",
					Lower:      &VersionEndpoint{Version: "1.0.0", Inclusive: true},  // 包含下端点
					Upper:      &VersionEndpoint{Version: "2.0.0", Inclusive: false}, // 排除上端点
					Fixed:      "1.9.0",                                              // 修复点（含该版本）
					// Qualifier conditions supplied in reverse key order.
					Qualifiers: []QualifierCondition{
						{Key: "arch", Value: "amd64"},
						{Key: "channel", Value: "stable"},
					},
				},
				{
					// References a strategy the caller never registered: must
					// preserve an unknown reason, never string-sort.
					ID:         "R2",
					Comparator: "strategy-not-registered",
					Qualifiers: []QualifierCondition{{Key: "channel", Value: "stable"}},
				},
			},
		}
		advDeb := Advisory{
			ID:   "ADV-2026-002",
			PURL: "pkg:deb/book/openssl?channel=stable&arch=amd64&severity=high",
			Rules: []Rule{
				// Supplied before D1 to prove rule ordering is canonical.
				{
					ID:         "D2",
					Comparator: "semver",
					Qualifiers: []QualifierCondition{{Key: "distro", Value: "debian"}}, // 清单从未提供
				},
				{
					ID:         "D1",
					Comparator: "dotted",
					Lower:      &VersionEndpoint{Version: "1.1.0", Inclusive: true},
					Upper:      &VersionEndpoint{Version: "3.1.0", Inclusive: true}, // 双端包含
					Fixed:      "3.0.0",
					Qualifiers: []QualifierCondition{
						{Key: "arch", Value: "amd64"},
						{Key: "channel", Value: "stable"},
					},
				},
			},
		}
		// Advisories supplied in reverse stable-ID order.
		advisories := []Advisory{advDeb, advAcme}

		manifestAcme0, err := FromString(manifestPURLs[0])
		c.Check(err == nil, "解析清单首条失败: %v", err)
		advisoryAcmeParsed, err := FromString(advAcme.PURL)
		c.Check(err == nil, "解析 ADV-2026-001 PURL 失败: %v", err)
		c.Check(manifestAcme0.Identity().Key() == advisoryAcmeParsed.Identity().Key(),
			"清单与通告的 PURL qualifier 顺序/附加 qualifier 不同，但规范化身份键必须相同")

		debMixedCase, err := FromString(manifestPURLs[12])
		c.Check(err == nil, "解析混合大小写 deb 清单条失败: %v", err)
		c.Check(debMixedCase.Type == "deb" && debMixedCase.Namespace == "book" && debMixedCase.Name == "openssl",
			"规范化身份必须把 DEB/Book/OpenSSL 归一为 deb/book/openssl，实际 %s/%s/%s",
			debMixedCase.Type, debMixedCase.Namespace, debMixedCase.Name)
		debAdvisoryParsed, err := FromString(advDeb.PURL)
		c.Check(err == nil, "解析 ADV-2026-002 PURL 失败: %v", err)
		c.Check(debMixedCase.Identity().Key() == debAdvisoryParsed.Identity().Key(),
			"混合大小写清单条与 deb 通告身份键必须相同")

		subpathRec, err := FromString(manifestPURLs[8])
		c.Check(err == nil, "解析带 subpath 清单条失败: %v", err)
		c.Check(subpathRec.Subpath == "vendor/bundle", "subpath 必须被解析保留，实际 %q", subpathRec.Subpath)
		c.Check(subpathRec.Identity().Key() == manifestAcme0.Identity().Key(),
			"subpath 不属于包身份键：带 #vendor/bundle 的记录必须与首条同身份")
		c.Check(subpathRec.Version == "1.5.0", "subpath 记录的版本仍应为 1.5.0，实际 %q", subpathRec.Version)

		qOrderA, err := FromString("pkg:generic/order-demo?channel=stable&arch=amd64")
		c.Check(err == nil, "解析 qualifier 顺序样例 A 失败: %v", err)
		qOrderB, err := FromString("pkg:generic/order-demo?arch=amd64&channel=stable")
		c.Check(err == nil, "解析 qualifier 顺序样例 B 失败: %v", err)
		c.Check(reflect.DeepEqual(qOrderA.Qualifiers.Map(), qOrderB.Qualifiers.Map()),
			"必须复用已有 qualifier 处理：不同顺序的 qualifier 归一后 Map 相等")

		// ---- 4. Run the library entry point --------------------------------
		evaluation, err := EvaluateAdvisories(records, advisories, registry)
		c.Check(err == nil, "主评估不应返回错误: %v", err)
		c.Check(evaluation != nil && len(evaluation.Records) == len(records),
			"评估结果必须与安装记录一一对应（%d 条）", len(records))

		// ---- 5. Table of expected per-record judgments ---------------------
		type advisoryExpectation struct {
			status AdvisoryStatus
			rules  map[string]RuleVerdict
		}
		type recordExpectation struct {
			state RecordState
			advs  map[string]advisoryExpectation
		}

		expected := []recordExpectation{
			// 0: acme 1.5.0 stable/amd64 —— R1 命中；R2 策略未注册未知；R3 撞上排他上端点
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusHit, map[string]RuleVerdict{"R1": RuleHit, "R2": RuleUnknown, "R3": RuleOutOfScope}},
			}},
			// 1: 1.9.0 恰在 R1 修复点 —— R1 范围外（修复）；R2 未知；R3 超上界
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusIncomplete, map[string]RuleVerdict{"R1": RuleOutOfScope, "R2": RuleUnknown, "R3": RuleOutOfScope}},
			}},
			// 2: 2.0.0 恰为 R1 排他上端点 —— 排除；R2 未知；R3 超上界
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusIncomplete, map[string]RuleVerdict{"R1": RuleOutOfScope, "R2": RuleUnknown, "R3": RuleOutOfScope}},
			}},
			// 3: 0.9.0 低于 R1 包含下端点 —— R1 范围外；但 R3（开放下端、<1.5.0）命中
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusHit, map[string]RuleVerdict{"R1": RuleOutOfScope, "R2": RuleUnknown, "R3": RuleHit}},
			}},
			// 4: edge 渠道同名包 —— 渠道已知不符合，三条规则全部范围外
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusOutOfScope, map[string]RuleVerdict{"R1": RuleOutOfScope, "R2": RuleOutOfScope, "R3": RuleOutOfScope}},
			}},
			// 5: stable 但 arm64 —— R1 架构不符；R2 只看 channel 故未知；R3 撞上排他上端点
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusIncomplete, map[string]RuleVerdict{"R1": RuleOutOfScope, "R2": RuleUnknown, "R3": RuleOutOfScope}},
			}},
			// 6: 缺 arch qualifier —— R1 信息不足；R2 策略未注册；R3 边界排除
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusIncomplete, map[string]RuleVerdict{"R1": RuleUnknown, "R2": RuleUnknown, "R3": RuleOutOfScope}},
			}},
			// 7: 无版本安装项照样进入结果 —— 带版本约束的规则全部未知
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusIncomplete, map[string]RuleVerdict{"R1": RuleUnknown, "R2": RuleUnknown, "R3": RuleUnknown}},
			}},
			// 8: 带 subpath 的同身份记录 —— 与记录 0 同样 R1 命中
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusHit, map[string]RuleVerdict{"R1": RuleHit, "R2": RuleUnknown, "R3": RuleOutOfScope}},
			}},
			// 9: 1.10.0 —— dotted 数值序下已过 R1 修复点 1.9.0（字符串排序会误判）
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusIncomplete, map[string]RuleVerdict{"R1": RuleOutOfScope, "R2": RuleUnknown, "R3": RuleOutOfScope}},
			}},
			// 10: 1.0.0-rc1 —— dotted 无法比较 R1 未知；semver 下 R3 命中（两比较器分歧）
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusHit, map[string]RuleVerdict{"R1": RuleUnknown, "R2": RuleUnknown, "R3": RuleHit}},
			}},
			// 11: 1.4.2 —— R1 命中、R3 命中、R2 未知：命中与未知同现
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-001": {AdvisoryStatusHit, map[string]RuleVerdict{"R1": RuleHit, "R2": RuleUnknown, "R3": RuleHit}},
			}},
			// 12: 混合大小写 deb/Book/OpenSSL 3.0.12 —— D1 已过修复点 3.0.0；D2 缺 distro
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-002": {AdvisoryStatusIncomplete, map[string]RuleVerdict{"D1": RuleOutOfScope, "D2": RuleUnknown}},
			}},
			// 13: deb/book/openssl 1.1.1 —— D1 命中；D2 仍缺 distro 未知
			{RecordStateAssessed, map[string]advisoryExpectation{
				"ADV-2026-002": {AdvisoryStatusHit, map[string]RuleVerdict{"D1": RuleHit, "D2": RuleUnknown}},
			}},
			// 14: 无任何对应身份通告 —— 独立的「未有通告数据」状态
			{RecordStateNoAdvisoryData, nil},
		}

		c.Check(len(evaluation.Records) == len(expected), "结果记录数应与期望表一致")
		for i, want := range expected {
			rec := &evaluation.Records[i]
			purl := manifestPURLs[i]
			c.Check(rec.InputIndex == i, "记录 %d 的 InputIndex 必须等于输入顺序", i)
			c.Check(rec.InputPURL == purl, "记录 %d 必须原样回显清单 PURL", i)
			c.Check(rec.Ref == fmt.Sprintf("manifest-row-%02d", i), "记录 %d 必须回显 Ref", i)
			c.Check(rec.State == want.state, "记录 %d（%s）状态应为 %s，实际 %s", i, purl, want.state, rec.State)

			gotAdvIDs := advisoryIDList(rec)
			wantAdvIDs := make([]string, 0, len(want.advs))
			for id := range want.advs {
				wantAdvIDs = append(wantAdvIDs, id)
			}
			sort.Strings(wantAdvIDs)
			c.Check(reflect.DeepEqual(gotAdvIDs, wantAdvIDs),
				"记录 %d 的通告必须按稳定通告编号排序且每条只出现一次：期望 %v，实际 %v", i, wantAdvIDs, gotAdvIDs)
			c.Check(sort.StringsAreSorted(gotAdvIDs), "记录 %d 的通告编号列表必须有序", i)

			for _, advID := range wantAdvIDs {
				adv := testAdvisoryByID(rec, advID)
				c.Check(adv != nil, "记录 %d 必须包含通告 %s", i, advID)
				if adv == nil {
					continue
				}
				we := want.advs[advID]
				c.Check(adv.Status == we.status,
					"记录 %d / 通告 %s 聚合状态应为 %s（命中>未知>范围外），实际 %s；规则理由：%s",
					i, advID, we.status, adv.Status, ruleReasonsText(adv))

				gotRuleIDs := ruleIDList(adv)
				wantRuleIDs := sortedMapKeys(we.rules)
				c.Check(reflect.DeepEqual(gotRuleIDs, wantRuleIDs),
					"记录 %d / 通告 %s 的规则必须按稳定规则编号排序：期望 %v，实际 %v",
					i, advID, wantRuleIDs, gotRuleIDs)

				for ruleID, wantVerdict := range we.rules {
					rule := testRuleByID(adv, ruleID)
					c.Check(rule != nil, "记录 %d / 通告 %s 必须保留规则 %s", i, advID, ruleID)
					if rule == nil {
						continue
					}
					c.Check(rule.Verdict == wantVerdict,
						"记录 %d / %s / 规则 %s 判定应为 %s，实际 %s；生效理由：%s",
						i, advID, ruleID, wantVerdict, rule.Verdict, rule.Reason)
					c.Check(rule.Reason != "", "记录 %d / %s / 规则 %s 必须返回生效理由", i, advID, ruleID)
				}
			}
		}

		// ---- 6. Effective-reason and three-valued condition checks --------
		rec0 := &evaluation.Records[0]
		a1 := testAdvisoryByID(rec0, "ADV-2026-001")
		r1_0 := testRuleByID(a1, "R1")
		c.Check(r1_0.Verdict == RuleHit && strings.Contains(r1_0.Reason, "确认命中"), "记录0/R1 应给出确认命中理由")
		c.Check(testCheckByLabelPrefix(r1_0, "qualifier:arch=amd64").Status == ConditionSatisfied, "记录0/R1 arch 条件应确认符合")
		c.Check(testCheckByLabelPrefix(r1_0, "qualifier:channel=stable").Status == ConditionSatisfied, "记录0/R1 channel 条件应确认符合")
		c.Check(testCheckByLabelPrefix(r1_0, "lower:>=1.0.0").Status == ConditionSatisfied, "记录0/R1 包含下端点应符合")
		c.Check(testCheckByLabelPrefix(r1_0, "upper:<2.0.0").Status == ConditionSatisfied, "记录0/R1 排他上端点应符合")
		c.Check(testCheckByLabelPrefix(r1_0, "fix:<1.9.0").Status == ConditionSatisfied, "记录0/R1 版本早于修复点应保持适用")

		r1_1 := testRuleByID(testAdvisoryByID(&evaluation.Records[1], "ADV-2026-001"), "R1")
		c.Check(r1_1.Verdict == RuleOutOfScope, "记录1/R1 在修复点 1.9.0 当天必须范围外")
		c.Check(testCheckByLabelPrefix(r1_1, "fix:<1.9.0").Status == ConditionFailed, "记录1/R1 修复点条件必须判定不符合")
		c.Check(strings.Contains(r1_1.Reason, "修复点 1.9.0") && strings.Contains(r1_1.Reason, "不再影响"),
			"记录1/R1 理由必须说明到达修复点后规则失效：%s", r1_1.Reason)

		r1_2 := testRuleByID(testAdvisoryByID(&evaluation.Records[2], "ADV-2026-001"), "R1")
		c.Check(testCheckByLabelPrefix(r1_2, "upper:<2.0.0").Status == ConditionFailed, "记录2/R1 排他上端点 2.0.0 当天必须排除")
		c.Check(strings.Contains(r1_2.Reason, "2.0.0"), "记录2/R1 理由应点名排他上端点版本")

		r1_3 := testRuleByID(testAdvisoryByID(&evaluation.Records[3], "ADV-2026-001"), "R1")
		c.Check(testCheckByLabelPrefix(r1_3, "lower:>=1.0.0").Status == ConditionFailed, "记录3/R1 0.9.0 低于包含下端点必须不符合")

		r1_4 := testRuleByID(testAdvisoryByID(&evaluation.Records[4], "ADV-2026-001"), "R1")
		ch4 := testCheckByLabelPrefix(r1_4, "qualifier:channel=stable")
		c.Check(ch4 != nil && ch4.Status == ConditionFailed && strings.Contains(ch4.Detail, "edge"),
			"记录4/R1 同名 edge 渠道必须是已知 qualifier 不符合（渠道限定）")
		r2_4 := testRuleByID(testAdvisoryByID(&evaluation.Records[4], "ADV-2026-001"), "R2")
		c.Check(r2_4.Verdict == RuleOutOfScope, "记录4/R2 虽引用未注册策略，但 channel 已知不符合时必须判范围外（AND 三值逻辑）")

		r1_5 := testRuleByID(testAdvisoryByID(&evaluation.Records[5], "ADV-2026-001"), "R1")
		arch5 := testCheckByLabelPrefix(r1_5, "qualifier:arch=amd64")
		c.Check(arch5 != nil && arch5.Status == ConditionFailed && strings.Contains(arch5.Detail, "arm64"),
			"记录5/R1 arm64 架构必须已知不符合")

		r1_6 := testRuleByID(testAdvisoryByID(&evaluation.Records[6], "ADV-2026-001"), "R1")
		arch6 := testCheckByLabelPrefix(r1_6, "qualifier:arch=amd64")
		c.Check(r1_6.Verdict == RuleUnknown, "记录6/R1 缺 arch 限定条件必须信息不足")
		c.Check(arch6 != nil && arch6.Status == ConditionUnknown && strings.Contains(arch6.Detail, "缺少限定条件"),
			"记录6/R1 必须保留缺限定条件的未知理由")

		r1_7 := testRuleByID(testAdvisoryByID(&evaluation.Records[7], "ADV-2026-001"), "R1")
		c.Check(r1_7.Verdict == RuleUnknown, "记录7 无版本项的版本约束规则必须未知而非丢弃")
		missVer := testCheckByLabelPrefix(r1_7, "version:missing")
		c.Check(missVer != nil && missVer.Status == ConditionUnknown && strings.Contains(missVer.Detail, "没有版本号"),
			"记录7/R1 必须保留安装项缺版本的理由")

		r1_9 := testRuleByID(testAdvisoryByID(&evaluation.Records[9], "ADV-2026-001"), "R1")
		c.Check(r1_9.Verdict == RuleOutOfScope, "记录9/R1 1.10.0 在数值比较下已修复，必须范围外")
		c.Check(testCheckByLabelPrefix(r1_9, "fix:<1.9.0").Status == ConditionFailed,
			"记录9/R1 必须用 dotted 数值比较得出 1.10.0 >= 1.9.0")
		numCmp, numErr := dottedCmp("1.10.0", "1.9.0")
		c.Check(numErr == nil && numCmp > 0, "旁证：dotted 策略确实把 1.10.0 排在 1.9.0 之后（无字符串回退）")

		a10 := testAdvisoryByID(&evaluation.Records[10], "ADV-2026-001")
		r1_10 := testRuleByID(a10, "R1")
		r3_10 := testRuleByID(a10, "R3")
		c.Check(r1_10.Verdict == RuleUnknown && strings.Contains(r1_10.Reason, "无法比较"),
			"记录10/R1 dotted 无法比较 rc 版本时必须保留未知理由")
		c.Check(r3_10.Verdict == RuleHit, "记录10/R3 semver 能比较 rc 版本并命中（两个不同比较器的分歧）")
		rcCmp, rcErr := semverCmp("1.0.0-rc1", "1.5.0")
		c.Check(rcErr == nil && rcCmp < 0, "旁证：semver 策略认定 1.0.0-rc1 < 1.5.0")

		a11 := testAdvisoryByID(&evaluation.Records[11], "ADV-2026-001")
		c.Check(a11.Status == AdvisoryStatusHit, "记录11 通告聚合应为命中（命中优先于未知）")
		c.Check(ruleIDList(a11) != nil && reflect.DeepEqual(ruleIDList(a11), []string{"R1", "R2", "R3"}),
			"记录11 规则编号必须排序且全部保留（含命中与信息缺口）")
		r2_11 := testRuleByID(a11, "R2")
		c.Check(r2_11.Verdict == RuleUnknown, "记录11/R2 未注册策略必须未知")
		regCheck := testCheckByLabelPrefix(r2_11, "comparator:strategy-not-registered")
		c.Check(regCheck != nil && regCheck.Status == ConditionUnknown && strings.Contains(regCheck.Detail, "未注册"),
			"记录11/R2 必须保留策略未注册的未知理由")
		c.Check(testRuleByID(a11, "R1").Verdict == RuleHit && testRuleByID(a11, "R3").Verdict == RuleHit,
			"记录11 必须同时存在确认命中的规则（命中与未知同现）")

		a12 := testAdvisoryByID(&evaluation.Records[12], "ADV-2026-002")
		c.Check(a12.Status == AdvisoryStatusIncomplete, "记录12/ADV-002 应为信息不足聚合（D1 范围外 + D2 未知）")
		d1_12 := testRuleByID(a12, "D1")
		d2_12 := testRuleByID(a12, "D2")
		c.Check(d1_12.Verdict == RuleOutOfScope && testCheckByLabelPrefix(d1_12, "fix:<3.0.0").Status == ConditionFailed,
			"记录12/D1 3.0.12 已过修复点 3.0.0 必须范围外")
		d2Qual := testCheckByLabelPrefix(d2_12, "qualifier:distro=debian")
		c.Check(d2_12.Verdict == RuleUnknown && d2Qual != nil && d2Qual.Status == ConditionUnknown,
			"记录12/D2 缺少显式列出的 distro 限定条件必须未知")

		a13 := testAdvisoryByID(&evaluation.Records[13], "ADV-2026-002")
		c.Check(a13.Status == AdvisoryStatusHit, "记录13/ADV-002 应有 D1 确认命中")
		c.Check(testRuleByID(a13, "D1").Verdict == RuleHit, "记录13/D1 1.1.1 位于双包含区间且早于修复点应命中")
		c.Check(testRuleByID(a13, "D2").Verdict == RuleUnknown, "记录13/D2 仍因缺 distro 未知，但不影响命中聚合")

		rec14 := &evaluation.Records[14]
		c.Check(rec14.State == RecordStateNoAdvisoryData, "记录14 必须是独立的未有通告数据状态")
		c.Check(len(rec14.Advisories) == 0, "未有通告数据的记录不应挂任何通告结果")
		c.Check(strings.Contains(rec14.Notice, "未有通告数据"), "无数据说明必须包含「未有通告数据」")
		c.Check(strings.Contains(rec14.Notice, "不能据此断言") || strings.Contains(rec14.Notice, "安全"),
			"无数据状态的说明必须明确不能据此断言软件安全：%s", rec14.Notice)

		// Output ordering across the whole result set: input order preserved.
		for i, rec := range evaluation.Records {
			c.Check(rec.InputIndex == i, "整体输出必须按安装输入顺序排列（位置 %d）", i)
		}

		// ---- 7. Same-number duplicate rule: dedupe + order independence ----
		dupRecord := []InstallRecord{{PURL: "pkg:generic/dup-lib@1.5.0?channel=stable", Ref: "dup-row"}}
		dupD1 := Rule{
			ID:         "DUP1",
			Comparator: "dotted",
			Lower:      &VersionEndpoint{Version: "1.0.0", Inclusive: true},
			Qualifiers: []QualifierCondition{{Key: "channel", Value: "stable"}},
		}
		dupD1SameContent := Rule{
			ID:         "DUP1",
			Comparator: "dotted",
			Lower:      &VersionEndpoint{Version: "1.0.0", Inclusive: true},
			Qualifiers: []QualifierCondition{{Key: "channel", Value: "stable"}},
		}
		dupD2 := Rule{
			ID:         "DUP2",
			Comparator: "semver",
			Upper:      &VersionEndpoint{Version: "2.0.0", Inclusive: false},
		}
		permutations := [][]Rule{
			{dupD1, dupD2, dupD1SameContent},
			{dupD1SameContent, dupD2, dupD1},
			{dupD2, dupD1, dupD1SameContent},
			{dupD1, dupD1SameContent, dupD2},
		}
		var summaries []string
		for pi, ruleOrder := range permutations {
			dupAdvs := []Advisory{{ID: "ADV-DUP", PURL: "pkg:generic/dup-lib", Rules: ruleOrder}}
			ev, derr := EvaluateAdvisories(dupRecord, dupAdvs, registry)
			c.Check(derr == nil, "排列 %d：同号同内容重复必须去重且不报错: %v", pi, derr)
			c.Check(ev != nil && len(ev.Records) == 1, "排列 %d：必须产出 1 条记录结果", pi)
			if ev == nil || len(ev.Records) != 1 || len(ev.Records[0].Advisories) != 1 {
				continue
			}
			adv := &ev.Records[0].Advisories[0]
			c.Check(len(adv.Rules) == 2, "排列 %d：同号同内容只保留一次，应剩 2 条规则，实际 %d", pi, len(adv.Rules))
			c.Check(reflect.DeepEqual(ruleIDList(adv), []string{"DUP1", "DUP2"}),
				"排列 %d：去重后规则必须按编号排序", pi)
			c.Check(testRuleByID(adv, "DUP1").Verdict == RuleHit, "排列 %d：DUP1 应命中", pi)
			c.Check(testRuleByID(adv, "DUP2").Verdict == RuleHit, "排列 %d：DUP2 应命中", pi)
			summaries = append(summaries, advisorySummary(ev))
		}
		c.Check(len(summaries) == len(permutations), "所有重复排列都应产生摘要")
		for i := 1; i < len(summaries); i++ {
			c.Check(summaries[i] == summaries[0],
				"同号重复的不同出现顺序必须得到完全一致的结果（顺序无关性）\n--- 基准 ---\n%s\n--- 排列 %d ---\n%s",
				summaries[0], i, summaries[i])
		}

		// Identical duplicate advisory entries also collapse to one result.
		dupAdvisorySet := []Advisory{
			{ID: "ADV-DUP", PURL: "pkg:generic/dup-lib", Rules: []Rule{dupD1, dupD2}},
			{ID: "ADV-DUP", PURL: "pkg:generic/dup-lib?channel=stable", Rules: []Rule{dupD1SameContent, dupD2}},
		}
		evDupAdv, derr := EvaluateAdvisories(dupRecord, dupAdvisorySet, registry)
		c.Check(derr == nil, "相同通告重复（PURL qualifier 不同但身份/内容相同）应去重: %v", derr)
		c.Check(evDupAdv != nil && len(evDupAdv.Records[0].Advisories) == 1,
			"同一公告对同一安装项只返回一次")

		// ---- 8. Conflicting same-number rules: data error before processing --
		callCount := 0
		countingRegistry := NewComparatorRegistry().Register("dotted", func(a, b string) (int, error) {
			callCount++
			return compareDottedNumeric(a, b)
		})
		conflictAdvisories := []Advisory{{
			ID:   "ADV-CONFLICT",
			PURL: "pkg:generic/conflict-lib",
			Rules: []Rule{
				{ID: "C1", Comparator: "dotted", Lower: &VersionEndpoint{Version: "1.0.0", Inclusive: true}},
				{ID: "C1", Comparator: "dotted", Lower: &VersionEndpoint{Version: "2.0.0", Inclusive: true}},
			},
		}}
		conflictRecords := []InstallRecord{{PURL: "pkg:generic/conflict-lib@1.5.0"}}
		evConflict, cerr := EvaluateAdvisories(conflictRecords, conflictAdvisories, countingRegistry)
		c.Check(cerr != nil, "同号但内容冲突的规则必须报告通告数据错误")
		c.Check(evConflict == nil, "通告数据错误时不得返回评估结果")
		c.Check(callCount == 0, "数据错误必须在处理任何安装项之前报告（比较器实际调用 %d 次，应为 0）", callCount)
		dataErr, isDataErr := cerr.(*AdvisoryDataError)
		c.Check(isDataErr, "错误类型必须是 *AdvisoryDataError，实际 %T", cerr)
		if isDataErr {
			c.Check(len(dataErr.Problems) >= 1, "AdvisoryDataError 必须携带问题明细")
			msg := cerr.Error()
			c.Check(strings.Contains(msg, "ADV-CONFLICT") && strings.Contains(msg, "C1"),
				"数据错误信息必须定位稳定通告编号与规则编号: %s", msg)
		}

		// NormalizeAdvisories surfaces the same validation contract directly.
		_, normErr := NormalizeAdvisories(conflictAdvisories)
		c.Check(normErr != nil, "NormalizeAdvisories 对同号冲突必须返回错误")
		canon, normOK := NormalizeAdvisories([]Advisory{advAcme, advDeb})
		c.Check(normOK == nil && len(canon) == 2, "合法通告集规范化应成功并保留两条通告")
		if normOK == nil {
			c.Check(canon[0].ID == "ADV-2026-001" && canon[1].ID == "ADV-2026-002",
				"规范化后通告必须按稳定编号排序")
		}

		// ---- 9. Stable status vocabulary is part of the library contract ----
		c.Check(string(RuleHit) == "hit" && string(RuleUnknown) == "unknown" && string(RuleOutOfScope) == "out_of_scope",
			"规则判定稳定字符串值必须保持")
		c.Check(string(AdvisoryStatusHit) == "hit" && string(AdvisoryStatusIncomplete) == "incomplete" &&
			string(AdvisoryStatusOutOfScope) == "out_of_scope", "通告聚合状态稳定字符串值必须保持")
		c.Check(string(RecordStateNoAdvisoryData) == "no_advisory_data", "未有通告数据状态值必须稳定")
	})
}

// ruleReasonsText joins rule reasons for diagnostic messages.
func ruleReasonsText(adv *AdvisoryResult) string {
	parts := make([]string, 0, len(adv.Rules))
	for _, r := range adv.Rules {
		parts = append(parts, fmt.Sprintf("%s=%s(%s)", r.ID, r.Verdict, r.Reason))
	}
	return strings.Join(parts, " | ")
}
