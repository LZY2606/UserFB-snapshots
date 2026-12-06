/*
Copyright (c) the purl authors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

package packageurl

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"testing"

	"github.com/package-url/packageurl-go/task_support/taskcheck"
)

// This regression test drives the advisory evaluation entry point added in
// advisory.go. It uses a fixed local offline manifest and a fixed team-reviewed
// advisory document stored under testdata/advisory (no network access, no
// lockfile parsing). The scenarios called out by the task are covered both by
// assertions over that fixed document and by the table-driven cases below:
//
//   - same-named package released through two channels with differently
//     ordered PURL qualifiers (M1 stable/amd64 vs M2 beta/arm64);
//   - version endpoints with include/exclude boundaries and open ends;
//   - the rule-scoped "fixed from this version" point;
//   - a confirmed hit and an information gap coexisting for one record;
//   - two distinct caller-supplied comparator strategies (semver numeric
//     segments vs major-only), plus unregistered and failing strategies;
//   - order-independence of duplicate same-number rules and conflict reporting
//     before any install record is processed.

// semverCompare is the first caller-supplied strategy: dot-separated numeric
// segments compared numerically, so 1.10.0 > 1.9.5 (unlike string ordering).
func semverCompare(a, b string) (int, error) {
	pa, err := parseNumericSegments(a)
	if err != nil {
		return 0, err
	}
	pb, err := parseNumericSegments(b)
	if err != nil {
		return 0, err
	}
	width := len(pa)
	if len(pb) > width {
		width = len(pb)
	}
	for i := 0; i < width; i++ {
		x, y := 0, 0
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

func parseNumericSegments(v string) ([]int, error) {
	v = strings.TrimPrefix(strings.TrimPrefix(v, "v"), "V")
	parts := strings.Split(v, ".")
	segments := make([]int, 0, len(parts))
	for _, part := range parts {
		if part == "" {
			return nil, fmt.Errorf("empty version segment in %q", v)
		}
		n, err := strconv.Atoi(part)
		if err != nil || n < 0 {
			return nil, fmt.Errorf("non-numeric version segment %q in %q", part, v)
		}
		segments = append(segments, n)
	}
	return segments, nil
}

// majorOnlyCompare is the second caller-supplied strategy: only the leading
// major component is compared, so 1.9.5 and 1.10.0 compare equal. It exists to
// prove the engine dispatches per rule strategy and never sorts as strings.
func majorOnlyCompare(a, b string) (int, error) {
	major := func(v string) (int, error) {
		v = strings.TrimPrefix(strings.TrimPrefix(v, "v"), "V")
		head, _, _ := strings.Cut(v, ".")
		n, err := strconv.Atoi(head)
		if err != nil {
			return 0, fmt.Errorf("major-only strategy cannot parse %q", v)
		}
		return n, nil
	}
	ma, err := major(a)
	if err != nil {
		return 0, err
	}
	mb, err := major(b)
	if err != nil {
		return 0, err
	}
	switch {
	case ma < mb:
		return -1, nil
	case ma > mb:
		return 1, nil
	default:
		return 0, nil
	}
}

// brokenCompare is a comparator strategy whose versions are never comparable.
func brokenCompare(a, b string) (int, error) {
	return 0, errors.New("broken comparator: cannot compare " + a + " with " + b)
}

func fixedComparators() Comparators {
	return Comparators{
		"semver":     VersionComparator(semverCompare),
		"major-only": VersionComparator(majorOnlyCompare),
		"broken":     VersionComparator(brokenCompare),
	}
}

func loadFixedRecords(t *testing.T) []InstallRecord {
	t.Helper()
	data, err := os.ReadFile(filepath.Join("testdata", "advisory", "manifest.json"))
	if err != nil {
		t.Fatalf("read fixed local manifest: %v", err)
	}
	var records []InstallRecord
	if err := json.Unmarshal(data, &records); err != nil {
		t.Fatalf("decode fixed local manifest: %v", err)
	}
	if len(records) == 0 {
		t.Fatal("fixed local manifest is empty")
	}
	return records
}

func loadFixedAdvisories(t *testing.T) []Advisory {
	t.Helper()
	data, err := os.ReadFile(filepath.Join("testdata", "advisory", "advisories.json"))
	if err != nil {
		t.Fatalf("read fixed advisory document: %v", err)
	}
	var advisories []Advisory
	if err := json.Unmarshal(data, &advisories); err != nil {
		t.Fatalf("decode fixed advisory document: %v", err)
	}
	if len(advisories) == 0 {
		t.Fatal("fixed advisory document is empty")
	}
	return advisories
}

func advisoryResultFor(result InstallResult, advisoryID string) (AdvisoryResult, bool) {
	for _, ar := range result.Advisories {
		if ar.AdvisoryID == advisoryID {
			return ar, true
		}
	}
	return AdvisoryResult{}, false
}

func ruleResultFor(ar AdvisoryResult, ruleID string) (RuleResult, bool) {
	for _, rr := range ar.Rules {
		if rr.RuleID == ruleID {
			return rr, true
		}
	}
	return RuleResult{}, false
}

// reverseRulesWithDupes returns a reversed copy of rules with identical copies
// of the named rules appended at the end (same number, same content).
func reverseRulesWithDupes(rules []Rule, duplicateIDs ...string) []Rule {
	out := make([]Rule, 0, len(rules)+len(duplicateIDs))
	for i := len(rules) - 1; i >= 0; i-- {
		out = append(out, rules[i])
	}
	byID := make(map[string]Rule, len(rules))
	for _, r := range rules {
		byID[r.ID] = r
	}
	for _, id := range duplicateIDs {
		if r, ok := byID[id]; ok {
			out = append(out, r)
		}
	}
	return out
}

func cloneAdvisoryWithRules(adv Advisory, rules []Rule) Advisory {
	adv.Rules = rules
	return adv
}

func TestAdvisory(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		records := loadFixedRecords(t)
		advisories := loadFixedAdvisories(t)
		comparators := fixedComparators()

		report, err := Evaluate(records, advisories, comparators)
		c.Check(err == nil, "固定清单 + 审过通告评估应成功，got error: %v", err)
		if err != nil {
			return
		}

		// ---- Structural contract: one result per manifest row, input order,
		// advisory/rule numbers sorted and unique within each result. ----
		c.Check(len(report) == len(records), "每条安装记录都必须返回一条结果：want %d got %d", len(records), len(report))
		for i, result := range report {
			c.Check(result.Index == i, "结果必须按安装输入顺序排列：row=%d Index=%d", i, result.Index)
			c.Check(result.Ref == records[i].Ref, "清单行标签应保留到结果：row=%d ref=%q want=%q", i, result.Ref, records[i].Ref)

			seenAdvisory := make(map[string]struct{})
			var previousAdvisoryID string
			for j, ar := range result.Advisories {
				c.Check(ar.AdvisoryID != "", "通告编号不得为空（row=%d）", i)
				_, duplicated := seenAdvisory[ar.AdvisoryID]
				c.Check(!duplicated, "同一通告对同一安装记录只返回一次：%s（row=%d）", ar.AdvisoryID, i)
				seenAdvisory[ar.AdvisoryID] = struct{}{}
				if j > 0 {
					c.Check(ar.AdvisoryID > previousAdvisoryID,
						"通告结果应按稳定通告编号排序：%q 应排在 %q 之后（row=%d）", previousAdvisoryID, ar.AdvisoryID, i)
				}
				previousAdvisoryID = ar.AdvisoryID

				var previousRuleID string
				seenRule := make(map[string]struct{})
				for k, rr := range ar.Rules {
					c.Check(rr.RuleID != "", "规则编号不得为空（%s row=%d）", ar.AdvisoryID, i)
					_, dupRule := seenRule[rr.RuleID]
					c.Check(!dupRule, "去重后同一规则编号不得重复出现：%s/%s", ar.AdvisoryID, rr.RuleID)
					seenRule[rr.RuleID] = struct{}{}
					if k > 0 {
						c.Check(rr.RuleID > previousRuleID,
							"规则结果应按稳定规则编号排序：%q 应在 %q 之后（%s row=%d）", previousRuleID, rr.RuleID, ar.AdvisoryID, i)
					}
					previousRuleID = rr.RuleID
				}
			}
		}

		// ---- Identity key: normalized type/namespace/name only; version and
		// subpath excluded, qualifier order/casing normalized away. ----
		widgetIdentity := PackageIdentity{Type: "generic", Namespace: "acme", Name: "widget"}
		widgetRows := []int{0, 1, 2, 3, 5, 6}
		for _, row := range widgetRows {
			c.Check(report[row].Identity == widgetIdentity,
				"同名包身份键应为规范化 type/namespace/name：row=%d got %#v", row, report[row].Identity)
			c.Check(len(report[row].Advisories) == 2,
				"widget 的两条通告（PURL qualifier 顺序与大小写不同）都应按身份匹配：row=%d got %d 条", row, len(report[row].Advisories))
		}
		c.Check(report[0].PURL == "pkg:generic/acme/widget@1.4.0?arch=amd64&channel=stable",
			"结果 PURL 应是 Normalize 后的规范形式（qualifier 按键排序、键小写）：got %q", report[0].PURL)

		// ---- No-advisory status is independent and must not imply safety. ----
		gadget := report[4]
		c.Check(gadget.Identity == (PackageIdentity{Type: "generic", Namespace: "acme", Name: "gadget"}),
			"gadget 行身份应为 acme/gadget：%#v", gadget.Identity)
		c.Check(gadget.Status == StatusNoAdvisoryData, "没有对应身份通告的安装项应返回独立的 no_advisory_data 状态：got %s", gadget.Status)
		c.Check(len(gadget.Advisories) == 0, "未有通告数据的记录不应携带任何通告判断")
		c.Check(gadget.Reason.Code == ReasonNoAdvisoryData, "无通告状态应有稳定理由码：got %s", gadget.Reason.Code)
		c.Check(strings.Contains(strings.ToLower(gadget.Reason.Message), "safe"),
			"无通告数据的理由必须声明不能据此断言软件安全：%s", gadget.Reason.Message)

		// ---- Fixed-manifest rule-level expectations (table of assertions). ----
		type ruleExpectation struct {
			row      int
			advisory string
			rule     string
			verdict  RuleVerdict
			code     string
			note     string
		}
		expectations := []ruleExpectation{
			// 同名双渠道：stable/amd64 的 M1 由 R-01 命中；beta/arm64 的 M2 由 R-02 命中，
			// 渠道只由规则显式列出的 qualifier 限定决定。
			{0, "ADV-001", "R-01", RuleHit, ReasonRuleMatched, "stable 渠道 1.4.0 落在 [1.0.0,2.0.0) 且 channel=stable"},
			{1, "ADV-001", "R-01", RuleOutOfScope, ReasonQualifierMismatch, "beta 渠道不满足 channel=stable（已知不符合）"},
			{1, "ADV-001", "R-02", RuleHit, ReasonRuleMatched, "beta/arm64 的 M2 满足 arch=arm64 且版本 >=1.0.0"},
			{0, "ADV-001", "R-02", RuleOutOfScope, ReasonQualifierMismatch, "amd64 不满足 arch=arm64"},
			// M3 带 channel=stable 但缺 arch：R-02 未发现不符合，但缺限定条件 → 信息不足。
			{2, "ADV-001", "R-02", RuleUnknown, ReasonQualifierMissing, "缺少规则要求的 arch 限定"},
			// 两个不同比较器：同一版本对 1.9.5 vs 1.10.0，semver 数值比较判小于，
			// major-only 策略判主版本相等；引擎必须按规则引用的策略分派且不做字符串排序。
			{2, "ADV-001", "R-03", RuleOutOfScope, ReasonVersionOutOfRange, "semver 下 1.9.5 < 1.10.0，不满足含下端点 1.10.0（字符串排序会误判命中）"},
			{2, "ADV-001", "R-04", RuleHit, ReasonRuleMatched, "major-only 下 1.9.5 与 1.10.0 主版本相同，含下端点成立"},
			{0, "ADV-001", "R-03", RuleOutOfScope, ReasonVersionOutOfRange, "semver 下 1.4.0 < 1.10.0"},
			{0, "ADV-001", "R-04", RuleHit, ReasonRuleMatched, "major-only 下 1.4.0 与 1.10.0 主版本相同"},
			// 策略未注册 / 版本无法比较：保留未知理由。
			{0, "ADV-001", "R-05", RuleUnknown, ReasonStrategyNotRegistered, "规则引用的策略未在调用者注册表中"},
			{0, "ADV-001", "R-06", RuleUnknown, ReasonVersionUncomparable, "比较器实现返回错误时不得回退字符串排序"},
			// 端点包含/排除边界：M6@1.9.5 恰为 R-07 含下边界；M7@2.0.0 恰为排他上边界。
			{5, "ADV-001", "R-07", RuleHit, ReasonRuleMatched, "下边界 inclusive，边界版本本身属于区间"},
			{6, "ADV-001", "R-07", RuleOutOfScope, ReasonVersionOutOfRange, "上边界 exclusive，2.0.0 被排除"},
			{6, "ADV-001", "R-01", RuleOutOfScope, ReasonVersionOutOfRange, "R-01 上边界 2.0.0 为 exclusive"},
			{0, "ADV-001", "R-07", RuleOutOfScope, ReasonVersionOutOfRange, "1.4.0 低于含下边界 1.9.5"},
			// 修复点仅限同一规则：1.4.0 < 1.5.0 仍受 F-01 影响；1.9.5/2.0.0 到达修复点后 F-01 范围外。
			{0, "ADV-002", "F-01", RuleHit, ReasonRuleMatched, "1.4.0 在修复点 1.5.0 之前"},
			{2, "ADV-002", "F-01", RuleOutOfScope, ReasonFixedVersionReached, "1.9.5 已达修复点 1.5.0 及之后"},
			{5, "ADV-002", "F-01", RuleOutOfScope, ReasonFixedVersionReached, "M6 1.9.5 同样已修复"},
			{6, "ADV-002", "F-01", RuleOutOfScope, ReasonFixedVersionReached, "M7 2.0.0 同样已修复"},
			// 无版本安装项照样进入结果；版本条件缺版本 → 未知；缺 qualifier 先报缺限定。
			{3, "ADV-002", "F-02", RuleUnknown, ReasonVersionMissing, "只有修复点的规则在无版本记录上无法比较"},
			{3, "ADV-001", "R-05", RuleUnknown, ReasonVersionMissing, "无版本且端点需要比较"},
			{3, "ADV-001", "R-01", RuleUnknown, ReasonQualifierMissing, "无版本记录也无 channel 限定，qualifier 缺项优先记录"},
		}
		for _, e := range expectations {
			result := report[e.row]
			ar, ok := advisoryResultFor(result, e.advisory)
			c.Check(ok, "%s：行 %d 应含通告 %s", e.note, e.row, e.advisory)
			if !ok {
				continue
			}
			rr, ok := ruleResultFor(ar, e.rule)
			c.Check(ok, "%s：通告 %s 应含规则 %s", e.note, e.advisory, e.rule)
			if !ok {
				continue
			}
			c.Check(rr.Verdict == e.verdict, "%s：%s/%s/%s 判定 want=%s got=%s（理由码=%s）",
				e.note, result.Ref, e.advisory, e.rule, e.verdict, rr.Verdict, rr.Reason.Code)
			c.Check(rr.Reason.Code == e.code, "%s：%s/%s/%s 理由码 want=%s got=%s（消息=%s）",
				e.note, result.Ref, e.advisory, e.rule, e.code, rr.Reason.Code, rr.Reason.Message)
		}

		// Unknown reasons must carry the concrete strategy/error detail.
		arM1, _ := advisoryResultFor(report[0], "ADV-001")
		r5, _ := ruleResultFor(arM1, "R-05")
		c.Check(strings.Contains(r5.Reason.Message, "unregistered-strategy"),
			"未注册策略的未知理由应保留策略名：%s", r5.Reason.Message)
		r6, _ := ruleResultFor(arM1, "R-06")
		c.Check(strings.Contains(r6.Reason.Message, "broken comparator"),
			"比较器失败的未知理由应保留底层错误：%s", r6.Reason.Message)

		// ---- Aggregation: hit > unknown > all-out-of-scope; all hit/unknown
		// rule numbers are retained. ----
		c.Check(arM1.Status == StatusConfirmedAffected, "M1/ADV-001 聚合应为确认命中：got %s", arM1.Status)
		c.Check(reflect.DeepEqual(arM1.HitRuleIDs, []string{"R-01", "R-04"}), "M1 实际命中规则编号：%v", arM1.HitRuleIDs)
		c.Check(reflect.DeepEqual(arM1.UnknownRuleIDs, []string{"R-05", "R-06"}), "M1 信息缺口规则编号保留：%v", arM1.UnknownRuleIDs)

		arM2, _ := advisoryResultFor(report[1], "ADV-001")
		c.Check(arM2.Status == StatusConfirmedAffected, "M2/ADV-001 经 beta 渠道规则确认命中：got %s", arM2.Status)
		c.Check(reflect.DeepEqual(arM2.HitRuleIDs, []string{"R-02"}), "M2 命中编号：%v", arM2.HitRuleIDs)
		c.Check(reflect.DeepEqual(arM2.UnknownRuleIDs, []string{"R-05", "R-06"}), "M2 缺口编号：%v", arM2.UnknownRuleIDs)

		arM3, _ := advisoryResultFor(report[2], "ADV-001")
		c.Check(arM3.Status == StatusConfirmedAffected, "命中与未知同现时聚合仍为确认命中：got %s", arM3.Status)
		c.Check(reflect.DeepEqual(arM3.HitRuleIDs, []string{"R-01", "R-04", "R-07"}), "M3 命中编号（排序）：%v", arM3.HitRuleIDs)
		c.Check(reflect.DeepEqual(arM3.UnknownRuleIDs, []string{"R-02", "R-05", "R-06"}), "M3 缺口编号（排序）：%v", arM3.UnknownRuleIDs)

		arM6, _ := advisoryResultFor(report[5], "ADV-001")
		c.Check(reflect.DeepEqual(arM6.HitRuleIDs, []string{"R-01", "R-04", "R-07"}), "M6 命中编号：%v", arM6.HitRuleIDs)
		c.Check(reflect.DeepEqual(arM6.UnknownRuleIDs, []string{"R-05", "R-06"}), "M6 缺口编号（arch 不符合 R-02 属范围外）：%v", arM6.UnknownRuleIDs)

		arM7, _ := advisoryResultFor(report[6], "ADV-001")
		c.Check(reflect.DeepEqual(arM7.HitRuleIDs, []string{"R-03", "R-04"}), "M7 命中编号：%v", arM7.HitRuleIDs)

		arM4a, _ := advisoryResultFor(report[3], "ADV-001")
		c.Check(arM4a.Status == StatusInsufficient, "无版本记录的 ADV-001 无命中且全缺口 → 信息不足：got %s", arM4a.Status)
		c.Check(len(arM4a.HitRuleIDs) == 0 && len(arM4a.UnknownRuleIDs) == 7,
			"M4 的 7 条规则都应留下缺口：hits=%v unknown=%v", arM4a.HitRuleIDs, arM4a.UnknownRuleIDs)
		arM4b, _ := advisoryResultFor(report[3], "ADV-002")
		c.Check(arM4b.Status == StatusInsufficient, "M4/ADV-002 应为信息不足：got %s", arM4b.Status)
		c.Check(report[3].Status == StatusInsufficient, "M4 安装级聚合应为信息不足：got %s", report[3].Status)

		for _, row := range []int{0, 1, 2, 5, 6} {
			c.Check(report[row].Status == StatusConfirmedAffected,
				"有确认命中的 widget 行 %d 安装级状态应为 confirmed_affected：got %s", row, report[row].Status)
		}

		// ---- Order independence: shuffled advisory/rule order plus identical
		// duplicate same-number rules/advisories must yield the same report. ----
		shuffled := []Advisory{
			cloneAdvisoryWithRules(advisories[1], reverseRulesWithDupes(advisories[1].Rules, "F-01")),
			cloneAdvisoryWithRules(advisories[0], reverseRulesWithDupes(advisories[0].Rules, "R-01", "R-04")),
			advisories[0], // same announcement id + identical content repeated
		}
		shuffledReport, err := Evaluate(records, shuffled, comparators)
		c.Check(err == nil, "乱序输入与同号相同重复不应报错：%v", err)
		c.Check(reflect.DeepEqual(report, shuffledReport),
			"同号相同内容去重、编号排序后，结果必须与输入顺序无关")

		// ---- Same rule number with conflicting content is data error and is
		// reported before processing any install item (nil report). ----
		conflictRuleA := Rule{
			ID: "D-1", Strategy: "semver",
			Lower: &VersionEndpoint{Version: "1.0.0", Inclusive: true},
			Upper: &VersionEndpoint{Version: "2.0.0", Inclusive: false},
		}
		conflictRuleB := Rule{
			ID: "D-1", Strategy: "semver",
			Lower: &VersionEndpoint{Version: "1.0.0", Inclusive: true},
			Upper: &VersionEndpoint{Version: "3.0.0", Inclusive: false},
		}
		conflictAdvisory := []Advisory{{ID: "ADV-C", PURL: "pkg:generic/acme/widget", Rules: []Rule{conflictRuleA, conflictRuleB}}}
		conflictReport, err := Evaluate(records, conflictAdvisory, comparators)
		c.Check(err != nil, "同号冲突必须返回通告数据错误")
		c.Check(conflictReport == nil, "冲突时不得返回任何安装结果（必须在处理安装项之前报告）")
		if err != nil {
			c.Check(strings.Contains(err.Error(), ReasonDuplicateRuleConflict) && strings.Contains(err.Error(), "D-1"),
				"冲突错误应带稳定错误码与规则编号：%v", err)
		}
		conflictReversed := []Advisory{{ID: "ADV-C", PURL: "pkg:generic/acme/widget", Rules: []Rule{conflictRuleB, conflictRuleA}}}
		conflictReportRev, errRev := Evaluate(records, conflictReversed, comparators)
		c.Check(errRev != nil && conflictReportRev == nil, "同号冲突的判定必须与规则输入顺序无关：err=%v report=%v", errRev, conflictReportRev)
		if errRev != nil {
			c.Check(strings.Contains(errRev.Error(), ReasonDuplicateRuleConflict), "逆序冲突错误码一致：%v", errRev)
		}

		advisoryIDConflict := []Advisory{
			{ID: "ADV-X", PURL: "pkg:generic/acme/widget"},
			{ID: "ADV-X", PURL: "pkg:generic/acme/other"},
		}
		_, errAdvConflict := Evaluate(records, advisoryIDConflict, comparators)
		c.Check(errAdvConflict != nil && strings.Contains(errAdvConflict.Error(), ReasonDuplicateAdvisoryConflict),
			"同号通告内容冲突也应作为通告数据错误报告：%v", errAdvConflict)

		// ---- Table-driven semantics for endpoints, open ends, three-valued
		// conditions and comparator dispatch. ----
		type tableCase struct {
			name        string
			purl        string
			rule        Rule
			comparators Comparators
			wantVerdict RuleVerdict
			wantCode    string
		}
		ep := func(version string, inclusive bool) *VersionEndpoint {
			return &VersionEndpoint{Version: version, Inclusive: inclusive}
		}
		tableCases := []tableCase{
			{name: "含下端点边界命中", purl: "pkg:generic/demo/pkg@1.0.0",
				rule:        Rule{ID: "T", Strategy: "semver", Lower: ep("1.0.0", true)},
				comparators: comparators, wantVerdict: RuleHit, wantCode: ReasonRuleMatched},
			{name: "排他下端点边界范围外", purl: "pkg:generic/demo/pkg@1.0.0",
				rule:        Rule{ID: "T", Strategy: "semver", Lower: ep("1.0.0", false)},
				comparators: comparators, wantVerdict: RuleOutOfScope, wantCode: ReasonVersionOutOfRange},
			{name: "含上端点边界命中", purl: "pkg:generic/demo/pkg@1.0.0",
				rule:        Rule{ID: "T", Strategy: "semver", Upper: ep("1.0.0", true)},
				comparators: comparators, wantVerdict: RuleHit, wantCode: ReasonRuleMatched},
			{name: "排他上端点边界范围外", purl: "pkg:generic/demo/pkg@1.0.0",
				rule:        Rule{ID: "T", Strategy: "semver", Upper: ep("1.0.0", false)},
				comparators: comparators, wantVerdict: RuleOutOfScope, wantCode: ReasonVersionOutOfRange},
			{name: "双端开放且无版本的记录也能命中纯 qualifier 无关规则", purl: "pkg:generic/demo/pkg",
				rule:        Rule{ID: "T", Strategy: "semver"},
				comparators: comparators, wantVerdict: RuleHit, wantCode: ReasonRuleMatched},
			{name: "无版本记录遇到有界规则缺版本→未知", purl: "pkg:generic/demo/pkg",
				rule:        Rule{ID: "T", Strategy: "semver", Lower: ep("1.0.0", true)},
				comparators: comparators, wantVerdict: RuleUnknown, wantCode: ReasonVersionMissing},
			{name: "缺限定条件→未知而非武断范围外", purl: "pkg:generic/demo/pkg@1.0.0",
				rule:        Rule{ID: "T", Strategy: "semver", Qualifiers: []QualifierConstraint{{Key: "channel", Value: "stable"}}},
				comparators: comparators, wantVerdict: RuleUnknown, wantCode: ReasonQualifierMissing},
			{name: "限定值已知不符→范围外", purl: "pkg:generic/demo/pkg@1.0.0?channel=beta",
				rule:        Rule{ID: "T", Strategy: "semver", Qualifiers: []QualifierConstraint{{Key: "channel", Value: "stable"}}},
				comparators: comparators, wantVerdict: RuleOutOfScope, wantCode: ReasonQualifierMismatch},
			{name: "限定值相符→命中", purl: "pkg:generic/demo/pkg@1.0.0?channel=stable",
				rule:        Rule{ID: "T", Strategy: "semver", Qualifiers: []QualifierConstraint{{Key: "channel", Value: "stable"}}},
				comparators: comparators, wantVerdict: RuleHit, wantCode: ReasonRuleMatched},
			{name: "排除型限定：不同值符合", purl: "pkg:generic/demo/pkg@1.0.0?arch=amd64",
				rule:        Rule{ID: "T", Strategy: "semver", Qualifiers: []QualifierConstraint{{Key: "arch", Value: "arm64", Exclude: true}}},
				comparators: comparators, wantVerdict: RuleHit, wantCode: ReasonRuleMatched},
			{name: "排除型限定：被排除值出现→范围外", purl: "pkg:generic/demo/pkg@1.0.0?arch=arm64",
				rule:        Rule{ID: "T", Strategy: "semver", Qualifiers: []QualifierConstraint{{Key: "arch", Value: "arm64", Exclude: true}}},
				comparators: comparators, wantVerdict: RuleOutOfScope, wantCode: ReasonQualifierMismatch},
			{name: "修复点等值即不再受规则影响", purl: "pkg:generic/demo/pkg@1.5.0",
				rule:        Rule{ID: "T", Strategy: "semver", FixedVersion: "1.5.0"},
				comparators: comparators, wantVerdict: RuleOutOfScope, wantCode: ReasonFixedVersionReached},
			{name: "修复点之前仍命中", purl: "pkg:generic/demo/pkg@1.4.9",
				rule:        Rule{ID: "T", Strategy: "semver", FixedVersion: "1.5.0"},
				comparators: comparators, wantVerdict: RuleHit, wantCode: ReasonRuleMatched},
			{name: "引用未注册策略→未知理由", purl: "pkg:generic/demo/pkg@1.0.0",
				rule:        Rule{ID: "T", Strategy: "ghost-strategy", Lower: ep("1.0.0", true)},
				comparators: comparators, wantVerdict: RuleUnknown, wantCode: ReasonStrategyNotRegistered},
			{name: "比较器报错→未知理由且不回退字符串排序", purl: "pkg:generic/demo/pkg@1.9.5",
				rule:        Rule{ID: "T", Strategy: "broken", Lower: ep("1.10.0", true)},
				comparators: comparators, wantVerdict: RuleUnknown, wantCode: ReasonVersionUncomparable},
			{name: "数值比较而非字符串排序（1.9.5 不满足 >=1.10.0）", purl: "pkg:generic/demo/pkg@1.9.5",
				rule:        Rule{ID: "T", Strategy: "semver", Lower: ep("1.10.0", true)},
				comparators: comparators, wantVerdict: RuleOutOfScope, wantCode: ReasonVersionOutOfRange},
		}
		for _, tc := range tableCases {
			caseAdvisories := []Advisory{{ID: "AT", PURL: "pkg:generic/demo/pkg", Rules: []Rule{tc.rule}}}
			caseReport, caseErr := Evaluate([]InstallRecord{{PURL: tc.purl}}, caseAdvisories, tc.comparators)
			c.Check(caseErr == nil, "表用例 %q 评估不应报错：%v", tc.name, caseErr)
			if caseErr != nil {
				continue
			}
			ar := caseReport[0].Advisories[0]
			rr := ar.Rules[0]
			c.Check(rr.Verdict == tc.wantVerdict, "表用例 %q：判定 want=%s got=%s（%s）", tc.name, tc.wantVerdict, rr.Verdict, rr.Reason.Message)
			c.Check(rr.Reason.Code == tc.wantCode, "表用例 %q：理由码 want=%s got=%s", tc.name, tc.wantCode, rr.Reason.Code)
		}

		// ---- Per-rule comparator dispatch: each rule invokes its own strategy. ----
		var callsA, callsB int
		spyComparators := Comparators{
			"spy-a": func(a, b string) (int, error) { callsA++; return semverCompare(a, b) },
			"spy-b": func(a, b string) (int, error) { callsB++; return majorOnlyCompare(a, b) },
		}
		spyAdvisory := []Advisory{{
			ID:   "AS",
			PURL: "pkg:generic/demo/pkg",
			Rules: []Rule{
				{ID: "UA", Strategy: "spy-a", Lower: ep("1.0.0", true)},
				{ID: "UB", Strategy: "spy-b", Lower: ep("1.0.0", true)},
			},
		}}
		spyReport, spyErr := Evaluate([]InstallRecord{{PURL: "pkg:generic/demo/pkg@1.2.0"}}, spyAdvisory, spyComparators)
		c.Check(spyErr == nil, "比较器分派用例不应报错：%v", spyErr)
		c.Check(callsA == 1 && callsB == 1, "每条规则必须调用其引用的比较器策略各一次：spy-a=%d spy-b=%d", callsA, callsB)
		if spyErr == nil {
			spyAR := spyReport[0].Advisories[0]
			ua, _ := ruleResultFor(spyAR, "UA")
			ub, _ := ruleResultFor(spyAR, "UB")
			c.Check(ua.Verdict == RuleHit && ub.Verdict == RuleHit, "两个已注册策略都应正常给出命中：UA=%s UB=%s", ua.Verdict, ub.Verdict)
		}

		// ---- Input validation errors for malformed documents/records. ----
		_, errBadAdvisory := Evaluate(records, []Advisory{{ID: "BAD", PURL: "not-a-purl"}}, comparators)
		c.Check(errBadAdvisory != nil, "通告 PURL 无法解析时应返回通告数据错误：%v", errBadAdvisory)
		_, errBadRecord := Evaluate([]InstallRecord{{PURL: "not-a-purl"}}, nil, comparators)
		c.Check(errBadRecord != nil, "安装 PURL 无法解析时应返回错误：%v", errBadRecord)
	})
}
