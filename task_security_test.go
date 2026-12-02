package ssh_config_test

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"strings"
	"testing"

	sshcfg "github.com/kevinburke/ssh_config"
	"github.com/kevinburke/ssh_config/audit"
	"github.com/kevinburke/ssh_config/task_review/taskcheck"
)

// memLoader is the in-memory, read-only Loader used by the security
// contract. It never touches the filesystem, never reads default ssh
// directories and never starts ssh or connects anywhere. The test mutates
// its maps between re-audits to simulate the five contract scenarios.
type memLoader struct {
	files     map[string][]byte
	rules     map[string][]string
	readErr   map[string]error
	ruleErr   map[string]error
	fileReads int
	ruleCalls int
}

func newMemLoader() *memLoader {
	return &memLoader{
		files:   make(map[string][]byte),
		rules:   make(map[string][]string),
		readErr: make(map[string]error),
		ruleErr: make(map[string]error),
	}
}

func (m *memLoader) ReadFile(name string) ([]byte, error) {
	m.fileReads++
	if err := m.readErr[name]; err != nil {
		return nil, err
	}
	b, ok := m.files[name]
	if !ok {
		return nil, errors.New("memLoader: no in-memory file for canonical name " + name)
	}
	return append([]byte(nil), b...), nil
}

func (m *memLoader) MatchSet(rule string) ([]string, error) {
	m.ruleCalls++
	if err := m.ruleErr[rule]; err != nil {
		return nil, err
	}
	matches, ok := m.rules[rule]
	if !ok {
		// An unknown logical rule behaves like a zero-match rule.
		return []string{}, nil
	}
	return append([]string(nil), matches...), nil
}

func shaHex(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

// lineOf returns the 1-based line number containing needle, or -1.
func lineOf(data, needle string) int {
	for i, ln := range strings.Split(string(data), "\n") {
		if strings.Contains(ln, needle) {
			return i + 1
		}
	}
	return -1
}

func equalStrings(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func ruleChange(rep *audit.ReauditReport, rule string) *audit.RuleChange {
	if rep == nil {
		return nil
	}
	for i := range rep.Rules {
		if rep.Rules[i].Rule == rule {
			return &rep.Rules[i]
		}
	}
	return nil
}

func leafChange(rep *audit.ReauditReport, name string) *audit.LeafChange {
	if rep == nil {
		return nil
	}
	for i := range rep.Leaves {
		if rep.Leaves[i].Name == name {
			return &rep.Leaves[i]
		}
	}
	return nil
}

// ---- Fixture graph -------------------------------------------------------
//
//	main (entry)
//	  Include rule-one          -> shared                 (edge E1)
//	  Include rule-entries      -> entry2
//	                                 entry2: Include rule-two -> shared (edge E2)
//	  Include rule-order        -> order-a, order-b        (ordered match set)
//	  Include rule-empty        -> []                     (zero-match, later gains)
//	  Include rule-always-empty -> []                     (stays empty)
//	  Include rule-broken       -> broken-leaf            (later read fails)
//	  Host mainonly / User main-only-value                (main's own option)

const mainFixture = `# offline compliance fixture - main config (in-memory)
Include rule-one
Include rule-entries
Include rule-order
Include rule-empty
Include rule-always-empty
Include rule-broken
Host mainonly
    User main-only-value
`

const sharedFixture = `Host app
    User shared-user
    IdentityFile shared-key.pem
`

const entry2Fixture = `Include rule-two
`

const orderAFixture = `Host orderhost
    User order-a-first
`

const orderBFixture = `Host orderhost
    User order-b-second
`

const newcomerFixture = `Host emptyhost
    User empty-new-user
`

const brokenFixture = `Host brokenhost
    User broken-ok
`

const plainFixture = `Host plainhost
    User plain-value
`

// TestTaskSecurityContract exercises the offline snapshot contract
// end to end. Every assertion is recorded through taskcheck.C; the
// taskcheck Run wrapper fails the suite on an empty check set, a skip
// (the body never calls Skip) or an abnormal return.
func TestTaskSecurityContract(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		m := newMemLoader()
		m.files["main"] = []byte(mainFixture)
		m.files["shared"] = []byte(sharedFixture)
		m.files["entry2"] = []byte(entry2Fixture)
		m.files["order-a"] = []byte(orderAFixture)
		m.files["order-b"] = []byte(orderBFixture)
		m.files["newcomer"] = []byte(newcomerFixture)
		m.files["broken-leaf"] = []byte(brokenFixture)
		m.files["plain"] = []byte(plainFixture)
		m.rules["rule-one"] = []string{"shared"}
		m.rules["rule-entries"] = []string{"entry2"}
		m.rules["rule-order"] = []string{"order-a", "order-b"}
		m.rules["rule-empty"] = []string{}
		m.rules["rule-always-empty"] = []string{}
		m.rules["rule-broken"] = []string{"broken-leaf"}
		m.rules["rule-two"] = []string{"shared"}

		// ---- Entry point 1: generate the first confirmed snapshot ----
		s0, err := audit.Generate("main", m)
		c.Check(err == nil && s0 != nil, "generate: initial snapshot must build, got err=%v", err)
		if s0 == nil {
			return
		}
		reg := audit.NewRegistry("main", m)
		c.Check(reg.Publish(s0) == nil, "registry: publish initial snapshot")

		c.Check(len(s0.LeafOrder) == 6, "graph: six distinct leaves bound (main/shared/entry2/order-a/order-b/broken), got %d", len(s0.LeafOrder))
		c.Check(s0.FileReads == 6, "graph: six ReadFile calls (converging leaf read once), got %d", s0.FileReads)
		c.Check(s0.RuleCalls == 7, "graph: seven MatchSet calls (six main lines + rule-two in entry2), got %d", s0.RuleCalls)
		c.Check(len(s0.Rules) == 7, "graph: seven rule records preserved, got %d", len(s0.Rules))
		c.Check(len(s0.ZeroMatchRules()) == 2, "graph: two zero-match rules preserved, got %d", len(s0.ZeroMatchRules()))

		// ---- [1] Two rules point at the same leaf --------------------
		sharedLeaf, ok := s0.Leaf("shared")
		c.Check(ok && sharedLeaf != nil, "[1] shared leaf is bound")
		if sharedLeaf != nil {
			c.Check(sharedLeaf.SHA256 == shaHex([]byte(sharedFixture)), "[1] shared binds exactly one digest of the initial bytes")
			c.Check(bytes.Equal(sharedLeaf.Bytes, []byte(sharedFixture)), "[1] shared binds exactly one byte copy")
		}
		sharedEdges := s0.EdgesTo("shared")
		c.Check(len(sharedEdges) == 2, "[1] two distinct source edges point at shared, got %d", len(sharedEdges))
		if len(sharedEdges) == 2 {
			c.Check(sharedEdges[0].Parent == "main" && sharedEdges[0].Rule == "rule-one",
				"[1] edge A is main:%d rule-one, got %s:%s", lineOf(mainFixture, "Include rule-one"), sharedEdges[0].Parent, sharedEdges[0].Rule)
			c.Check(sharedEdges[0].Line == lineOf(mainFixture, "Include rule-one"), "[1] edge A keeps the Include line number (%d)", sharedEdges[0].Line)
			c.Check(sharedEdges[1].Parent == "entry2" && sharedEdges[1].Rule == "rule-two",
				"[1] edge B is entry2:1 rule-two, got %s:%s", sharedEdges[1].Parent, sharedEdges[1].Rule)
			c.Check(sharedEdges[1].Line == lineOf(entry2Fixture, "Include rule-two"), "[1] edge B keeps its Include line number (%d)", sharedEdges[1].Line)
			c.Check(sharedEdges[0].ID != sharedEdges[1].ID, "[1] source edge IDs differ")
			c.Check(sharedEdges[0].ChildSeq == sharedLeaf.ReadSeq && sharedEdges[1].ChildSeq == sharedLeaf.ReadSeq,
				"[1] both edges reference the single shared ReadSeq=%d", sharedLeaf.ReadSeq)
		}

		// Zero-match rules and their Include lines are saved.
		var emptyRec, alwaysRec *audit.RuleRecord
		for _, r := range s0.Rules {
			switch r.Rule {
			case "rule-empty":
				emptyRec = r
			case "rule-always-empty":
				alwaysRec = r
			}
		}
		c.Check(emptyRec != nil && emptyRec.Empty && len(emptyRec.Matches) == 0, "[1] rule-empty recorded as zero-match")
		c.Check(emptyRec != nil && emptyRec.Line == lineOf(mainFixture, "Include rule-empty"), "[1] rule-empty Include line preserved at %d", emptyRec.Line)
		c.Check(strings.Contains(string(s0.Leaves["main"].Bytes), "Include rule-empty"), "[1] zero-match Include line remains inside confirmed main bytes")
		c.Check(alwaysRec != nil && alwaysRec.Empty && alwaysRec.Line == lineOf(mainFixture, "Include rule-always-empty"), "[1] rule-always-empty recorded with its line")

		// Option sources come only from the confirmed snapshot and keep
		// the library first-value / order semantics.
		srcApp, err := s0.Resolve("app", "User")
		c.Check(err == nil, "[1] Resolve(app,User) error: %v", err)
		c.Check(srcApp.Found && srcApp.Value == "shared-user", "[1] first-value app/User is shared-user via the earlier Include, got %q", srcApp.Value)
		c.Check(srcApp.Leaf == "shared" && srcApp.Line == lineOf(sharedFixture, "User shared-user"),
			"[1] source locates shared User line (%s:%d)", srcApp.Leaf, srcApp.Line)
		c.Check(len(srcApp.Hops) == 1 && srcApp.Hops[0].Parent == "main" && srcApp.Hops[0].Rule == "rule-one",
			"[1] winning source edge is the direct rule-one edge, hops=%+v", srcApp.Hops)
		c.Check(strings.Join(srcApp.Path, "->") == "main->shared", "[1] source leaf chain main->shared, got %v", srcApp.Path)
		srcID, err := s0.Resolve("app", "IdentityFile")
		c.Check(err == nil && srcID.Found && srcID.Value == "shared-key.pem" && srcID.Leaf == "shared",
			"[1] IdentityFile source is shared, got %+v err=%v", srcID, err)
		allApp, err := s0.ResolveAll("app", "User")
		c.Check(err == nil && len(allApp) == 2, "[1] ResolveAll converges the two entries into two sources, got %d err=%v", len(allApp), err)
		if len(allApp) == 2 {
			c.Check(allApp[0].Leaf == "shared" && allApp[1].Leaf == "shared", "[1] both origins bind the same leaf")
			c.Check(allApp[0].Hops[0].Rule == "rule-one", "[1] origin A path uses rule-one: %+v", allApp[0].Hops)
			c.Check(len(allApp[1].Hops) == 2 && allApp[1].Hops[0].Rule == "rule-entries" && allApp[1].Hops[1].Rule == "rule-two",
				"[1] origin B keeps the distinct entry2 path: %+v", allApp[1].Hops)
			c.Check(allApp[0].Line == allApp[1].Line && allApp[0].Value == allApp[1].Value, "[1] both origins name the same KV in the one leaf")
		}
		// Main's own later block is shadowed by the top-level Include
		// under first-value ordering.
		srcMain, err := s0.Resolve("mainonly", "User")
		c.Check(err == nil && srcMain.Found && srcMain.Value == "main-only-value" && srcMain.Leaf == "main" &&
			srcMain.Line == lineOf(mainFixture, "User main-only-value"), "[1] main's own option source reported: %+v", srcMain)

		// The offline page renders relationships and sources from s0.
		page0 := s0.HTMLPage(audit.Query{Alias: "app", Key: "User"}, audit.Query{Alias: "orderhost", Key: "User"})
		c.Check(strings.Contains(page0, "Include 关系"), "[page] renders Include relationship section")
		c.Check(strings.Contains(page0, "rule-one") && strings.Contains(page0, "rule-two"), "[page] lists both rules/edges")
		c.Check(strings.Contains(page0, s0.Leaves["shared"].SHA256), "[page] prints the shared leaf digest")
		c.Check(strings.Contains(page0, "shared-user"), "[page] prints the resolved option value/source")
		c.Check(strings.Contains(page0, "零匹配"), "[page] renders zero-match rules")
		c.Check(!strings.Contains(page0, "http://") && !strings.Contains(page0, "https://"), "[page] is fully offline (no external URLs)")

		// Parity with the upstream library on a Include-free leaf: the
		// audit resolver applies the same first-value rule.
		sPlain, perr := audit.Generate("plain", m)
		c.Check(perr == nil && sPlain != nil, "[lib] plain snapshot builds: %v", perr)
		if sPlain != nil {
			psrc, rerr := sPlain.Resolve("plainhost", "User")
			c.Check(rerr == nil && psrc.Found && psrc.Value == "plain-value", "[lib] audit resolver value %q err=%v", psrc.Value, rerr)
			cfg, derr := sshcfg.DecodeBytes([]byte(plainFixture))
			c.Check(derr == nil, "[lib] upstream DecodeBytes on Include-free fixture: %v", derr)
			if cfg != nil {
				libVal, gerr := cfg.Get("plainhost", "User")
				c.Check(gerr == nil && libVal == psrc.Value, "[lib] audit first-value matches ssh_config.Config.Get (%q vs %q)", psrc.Value, libVal)
			}
		}

		// ---- [2] Change bytes without changing the canonical name ----
		sharedV2 := strings.Replace(sharedFixture, "User shared-user", "User shared-user-v2", 1)
		m.files["shared"] = []byte(sharedV2)
		repA, err := audit.Reaudit(s0, m)
		c.Check(err == nil && repA != nil && repA.Next != nil, "[2] re-audit after byte edit succeeds: err=%v", err)
		if repA != nil && repA.Next != nil {
			c.Check(reg.Publish(repA.Next) == nil, "[2] publish new snapshot s1")
			lc := leafChange(repA, "shared")
			c.Check(lc != nil && lc.Status == audit.LeafContentChanged, "[2] same name + different bytes => content-changed, got %+v", lc)
			c.Check(lc != nil && lc.OldSHA == shaHex([]byte(sharedFixture)) && lc.NewSHA == shaHex([]byte(sharedV2)) && lc.OldSHA != lc.NewSHA,
				"[2] content change carries old/new digests")
			nonContentRuleChanges := 0
			for _, rc := range repA.Rules {
				if rc.Status != audit.RuleUnchanged && rc.Status != audit.RuleStillEmpty {
					nonContentRuleChanges++
				}
			}
			c.Check(nonContentRuleChanges == 0, "[2] byte-only edit must not report match-set/order changes, got %d", nonContentRuleChanges)
			rcAlways := ruleChange(repA, "rule-always-empty")
			c.Check(rcAlways != nil && rcAlways.Status == audit.RuleStillEmpty, "[2] still-empty rule classified still-empty, got %+v", rcAlways)

			s1 := repA.Next
			newSrc, rerr := s1.Resolve("app", "User")
			c.Check(rerr == nil && newSrc.Found && newSrc.Value == "shared-user-v2" && newSrc.Leaf == "shared",
				"[2] new snapshot resolves changed bytes: %+v", newSrc)
			newAll, _ := s1.ResolveAll("app", "User")
			c.Check(len(newAll) == 2 && newAll[0].Value == "shared-user-v2" && newAll[1].Value == "shared-user-v2",
				"[2] both converging edges now source the new bytes, got %+v", newAll)

			// The original confirmed snapshot stays queryable unchanged.
			oldSrc, oerr := s0.Resolve("app", "User")
			c.Check(oerr == nil && oldSrc.Found && oldSrc.Value == "shared-user", "[2] OLD s0 still returns the original value, got %q", oldSrc.Value)
			c.Check(s0.Leaves["shared"].SHA256 == shaHex([]byte(sharedFixture)), "[2] OLD s0 digest binding immutable")
			oldAll, _ := s0.ResolveAll("app", "User")
			c.Check(len(oldAll) == 2 && oldAll[0].Value == "shared-user" && oldAll[1].Value == "shared-user", "[2] OLD s0 ResolveAll unchanged")
			c.Check(reg.Current() == s1, "[2] registry current is the new snapshot")
		}

		// ---- [3] Swap the ordered match set of rule-order -----------
		m.rules["rule-order"] = []string{"order-b", "order-a"}
		repB, err := audit.Reaudit(reg.Current(), m)
		c.Check(err == nil && repB != nil && repB.Next != nil, "[3] re-audit after order swap succeeds: err=%v", err)
		if repB != nil && repB.Next != nil {
			c.Check(reg.Publish(repB.Next) == nil, "[3] publish s2")
			rcOrder := ruleChange(repB, "rule-order")
			c.Check(rcOrder != nil && rcOrder.Status == audit.RuleOrderChanged, "[3] swapped order classified order-changed, got %+v", rcOrder)
			c.Check(rcOrder != nil && equalStrings(rcOrder.OldMatches, []string{"order-a", "order-b"}) &&
				equalStrings(rcOrder.NewMatches, []string{"order-b", "order-a"}), "[3] old/new ordered sets recorded")
			lcA := leafChange(repB, "order-a")
			lcB := leafChange(repB, "order-b")
			c.Check(lcA != nil && lcA.Status == audit.LeafUnchanged && lcB != nil && lcB.Status == audit.LeafUnchanged,
				"[3] leaf bytes unchanged by an order swap")

			s2 := repB.Next
			swapped, serr := s2.Resolve("orderhost", "User")
			c.Check(serr == nil && swapped.Found && swapped.Value == "order-b-second" && swapped.Leaf == "order-b" &&
				swapped.Line == lineOf(orderBFixture, "User order-b-second"), "[3] first-value now follows swapped order to order-b: %+v", swapped)
			swappedAll, _ := s2.ResolveAll("orderhost", "User")
			c.Check(len(swappedAll) == 2 && swappedAll[0].Leaf == "order-b" && swappedAll[1].Leaf == "order-a",
				"[3] ResolveAll order follows the swapped match set, got %+v", swappedAll)

			// Old snapshots re-query with the original order.
			old0, _ := s0.Resolve("orderhost", "User")
			c.Check(old0.Found && old0.Value == "order-a-first" && old0.Leaf == "order-a", "[3] s0 still uses original order: %+v", old0)
			old1, _ := repA.Next.Resolve("orderhost", "User")
			c.Check(old1.Found && old1.Value == "order-a-first" && old1.Leaf == "order-a", "[3] s1 (pre-swap) still uses original order")
			c.Check(reg.Current() == s2, "[3] registry current is s2")
		}

		// ---- [4] An empty rule gains matches ------------------------
		m.rules["rule-empty"] = []string{"newcomer"}
		repC, err := audit.Reaudit(reg.Current(), m)
		c.Check(err == nil && repC != nil && repC.Next != nil, "[4] re-audit after empty-rule gain succeeds: err=%v", err)
		if repC != nil && repC.Next != nil {
			c.Check(reg.Publish(repC.Next) == nil, "[4] publish s3")
			rcEmpty := ruleChange(repC, "rule-empty")
			c.Check(rcEmpty != nil && rcEmpty.Status == audit.RuleSetChanged, "[4] empty->matches classified match-set-changed, got %+v", rcEmpty)
			c.Check(rcEmpty != nil && len(rcEmpty.OldMatches) == 0 && equalStrings(rcEmpty.NewMatches, []string{"newcomer"}), "[4] old empty / new match recorded")
			rcAlways := ruleChange(repC, "rule-always-empty")
			c.Check(rcAlways != nil && rcAlways.Status == audit.RuleStillEmpty, "[4] the other empty rule remains still-empty, got %+v", rcAlways)

			s3 := repC.Next
			gained, gerr := s3.Resolve("emptyhost", "User")
			c.Check(gerr == nil && gained.Found && gained.Value == "empty-new-user" && gained.Leaf == "newcomer" &&
				gained.Line == lineOf(newcomerFixture, "User empty-new-user"), "[4] gained match supplies the option source: %+v", gained)
			old0Empty, _ := s0.Resolve("emptyhost", "User")
			c.Check(!old0Empty.Found, "[4] s0 had no emptyhost value (rule was zero-match)")
			old2Empty, _ := repB.Next.Resolve("emptyhost", "User")
			c.Check(!old2Empty.Found, "[4] s2 still had the rule empty")
			c.Check(reg.Current() == s3, "[4] registry current is s3")
		}

		// ---- [5] One read failure must retain reasons and not publish
		m.readErr["broken-leaf"] = errors.New("injected: broken-leaf unreadable")
		repE, err := audit.Reaudit(reg.Current(), m)
		c.Check(err != nil, "[5] re-audit with a read error returns an error")
		be, ok := audit.AsBuildError(err)
		c.Check(ok && be != nil, "[5] error is *audit.BuildError, got %T", err)
		c.Check(repE != nil && repE.Next == nil, "[5] failed candidate produces no new snapshot")
		c.Check(repE != nil && repE.Previous == reg.Current(), "[5] report keeps the previous good snapshot")
		if be != nil {
			c.Check(len(be.Issues) >= 1, "[5] failure reasons retained: %d issue(s)", len(be.Issues))
			foundRead := false
			for i := range be.Issues {
				is := &be.Issues[i]
				if is.Kind == audit.IssueReadFailed && is.Name == "broken-leaf" {
					foundRead = true
					c.Check(is.Location.Parent == "main" && is.Location.Rule == "rule-broken" &&
						is.Location.Line == lineOf(mainFixture, "Include rule-broken"),
						"[5] read failure explains its Include position: %+v", is.Location)
					c.Check(is.Err != nil && strings.Contains(is.Err.Error(), "injected"), "[5] underlying read reason preserved: %v", is.Err)
					c.Check(strings.Contains(be.Error(), "broken-leaf"), "[5] BuildError text names the failed leaf: %s", be.Error())
				}
			}
			c.Check(foundRead, "[5] the broken-leaf read-failed issue is present")
		}
		c.Check(reg.Current() != nil, "[5] registry still has a current snapshot")
		c.Check(reg.Current() == repC.Next, "[5] registry did not publish a half-new snapshot; current remains s3")
		hist := reg.History()
		c.Check(len(hist) == 4 && hist[3] == repC.Next, "[5] history holds s0..s3 only, got %d published", len(hist))
		brokenGood, berr := reg.Current().Resolve("brokenhost", "User")
		c.Check(berr == nil && brokenGood.Found && brokenGood.Value == "broken-ok" && brokenGood.Leaf == "broken-leaf",
			"[5] last good s3 still queries the previously read broken leaf: %+v", brokenGood)
		s0Again, _ := s0.Resolve("app", "User")
		c.Check(s0Again.Found && s0Again.Value == "shared-user", "[5] original s0 still re-queriable after the failed re-audit")
		s3App, _ := reg.Current().Resolve("app", "User")
		c.Check(s3App.Found && s3App.Value == "shared-user-v2", "[5] s3 still carries the content-changed bytes")

		// Registry entry points smoke test on an unaffected loader name.
		regPlain := audit.NewRegistry("plain", m)
		ps, perr := regPlain.Generate()
		c.Check(perr == nil && ps != nil, "[reg] Registry.Generate entry works: %v", perr)
		if ps != nil {
			prep, rerr := regPlain.Reaudit()
			c.Check(rerr == nil && prep != nil && prep.Next != nil && !prep.Changed, "[reg] Registry.Reaudit entry reports no drift for unchanged plain: err=%v", rerr)
			c.Check(regPlain.Current() == prep.Next, "[reg] successful registry re-audit publishes")
		}

		// ---- [6] Cycle detection explains the closing position -----
		cyc := newMemLoader()
		cyc.files["cyc-main"] = []byte("Include cyc-rule-a\n")
		cyc.files["cyc-a"] = []byte("Include cyc-rule-b\n")
		cyc.files["cyc-b"] = []byte("Include cyc-rule-main\n")
		cyc.rules["cyc-rule-a"] = []string{"cyc-a"}
		cyc.rules["cyc-rule-b"] = []string{"cyc-b"}
		cyc.rules["cyc-rule-main"] = []string{"cyc-main"}
		cycSnap, cycErr := audit.Generate("cyc-main", cyc)
		c.Check(cycSnap == nil && cycErr != nil, "[cycle] cyclic graph is rejected")
		cbe, cok := audit.AsBuildError(cycErr)
		c.Check(cok && cbe != nil, "[cycle] error is BuildError")
		if cbe != nil {
			var cycIssue *audit.Issue
			for i := range cbe.Issues {
				if cbe.Issues[i].Kind == audit.IssueCycle {
					cycIssue = &cbe.Issues[i]
				}
			}
			c.Check(cycIssue != nil, "[cycle] a cycle issue is recorded among %d issues", len(cbe.Issues))
			if cycIssue != nil {
				c.Check(cycIssue.Location.Parent == "cyc-b" && cycIssue.Location.Rule == "cyc-rule-main" && cycIssue.Location.Line == 1,
					"[cycle] closing edge located at cyc-b:1 cyc-rule-main, got %+v", cycIssue.Location)
				c.Check(len(cycIssue.Path) == 4 && cycIssue.Path[0] == "cyc-main" && cycIssue.Path[3] == "cyc-main",
					"[cycle] active chain repeated name explained: %v", cycIssue.Path)
				c.Check(strings.Contains(cycIssue.Message, "cyc-main -> cyc-a -> cyc-b -> cyc-main"), "[cycle] message names the full loop: %s", cycIssue.Message)
			}
		}

		// ---- [7] Depth limit with the exceeded edge position -------
		dl := newMemLoader()
		dl.files["d0"] = []byte("Include dr-0\n")
		dl.files["d1"] = []byte("Include dr-1\n")
		dl.files["d2"] = []byte("Include dr-2\n")
		dl.files["d3"] = []byte("Include dr-3\n")
		dl.rules["dr-0"] = []string{"d1"}
		dl.rules["dr-1"] = []string{"d2"}
		dl.rules["dr-2"] = []string{"d3"}
		_, dlErr := audit.Generate("d0", dl, audit.WithMaxDepth(1))
		dbe, dok := audit.AsBuildError(dlErr)
		c.Check(dok && dbe != nil, "[depth] depth-limited build returns BuildError: %v", dlErr)
		if dbe != nil {
			var di *audit.Issue
			for i := range dbe.Issues {
				if dbe.Issues[i].Kind == audit.IssueDepthLimit {
					di = &dbe.Issues[i]
				}
			}
			c.Check(di != nil, "[depth] depth-limit issue recorded")
			if di != nil {
				c.Check(di.Name == "d2" && di.Location.Parent == "d1" && di.Location.Rule == "dr-1" && di.Location.Line == 1,
					"[depth] limit explained at d1:1 dr-1 reaching d2, got name=%s loc=%+v", di.Name, di.Location)
			}
			c.Check(dl.fileReads == 2, "[depth] traversal stopped before reading d2/d3 (reads=%d)", dl.fileReads)
		}

		// ---- [8] Total read cap keeps all blocked reasons ----------
		rl := newMemLoader()
		rl.files["r-main"] = []byte("Include rr-0\nInclude rr-1\nInclude rr-2\n")
		rl.files["r-a"] = []byte("Host x\n    User a\n")
		rl.files["r-b"] = []byte("Host x\n    User b\n")
		rl.files["r-c"] = []byte("Host x\n    User c\n")
		rl.rules["rr-0"] = []string{"r-a"}
		rl.rules["rr-1"] = []string{"r-b"}
		rl.rules["rr-2"] = []string{"r-c"}
		_, rlErr := audit.Generate("r-main", rl, audit.WithMaxFileReads(2))
		rbe, rok := audit.AsBuildError(rlErr)
		c.Check(rok && rbe != nil, "[reads] read-capped build returns BuildError: %v", rlErr)
		if rbe != nil {
			limitIssues := 0
			for i := range rbe.Issues {
				if rbe.Issues[i].Kind == audit.IssueReadLimit {
					limitIssues++
				}
			}
			c.Check(limitIssues >= 2, "[reads] every blocked leaf keeps a reason (got %d read-limit issues)", limitIssues)
			c.Check(rl.fileReads == 2, "[reads] exactly two ReadFile calls issued despite three leaves, got %d", rl.fileReads)
		}

		// ---- [9] MatchSet call cap ---------------------------------
		kl := newMemLoader()
		kl.files["k-main"] = []byte("Include kr-0\nInclude kr-1\n")
		kl.rules["kr-0"] = []string{}
		kl.rules["kr-1"] = []string{}
		_, klErr := audit.Generate("k-main", kl, audit.WithMaxRuleCalls(1))
		kbe, kok := audit.AsBuildError(klErr)
		c.Check(kok && kbe != nil, "[rules] rule-call-capped build returns BuildError: %v", klErr)
		if kbe != nil {
			blocked := false
			for i := range kbe.Issues {
				if kbe.Issues[i].Kind == audit.IssueRuleLimit && kbe.Issues[i].Location.Rule == "kr-1" {
					blocked = true
				}
			}
			c.Check(blocked, "[rules] the second MatchSet (kr-1) is blocked with a located reason")
		}
	})
}
