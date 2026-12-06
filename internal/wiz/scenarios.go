package wiz

import (
	"encoding/json"
	"fmt"
	"os"
	"time"
)

// Scenario names correspond to materials/cases.json groups.
const (
	ScenarioNormal        = "normal"
	ScenarioCounterexample = "counterexample"
	ScenarioRecovery      = "recovery"
)

// SeedFile is one canonical file created by scenario seeding.
type SeedFile struct {
	RelPath string
	Content []byte
	Mode    uint32
	Dir     bool
}

// ScenarioSeed returns the pre-existing state for a named abstract case.
// These are real files/directories created under the designated target dir.
func ScenarioSeed(name string) []SeedFile {
	switch name {
	case ScenarioNormal:
		// cases.json normal: preexisting cfg="old" plus a directory that must
		// survive rollback and never be treated as a newly created directory.
		return []SeedFile{
			{RelPath: "cfg", Content: []byte("old"), Mode: 0o640},
			{RelPath: "existing-app-dir", Dir: true, Mode: 0o755},
			{RelPath: "existing-app-dir/keep.txt", Content: []byte("keep"), Mode: 0o644},
		}
	case ScenarioRecovery:
		// step2 overwrites this seeded config; its backup must keep "old-recovery".
		return []SeedFile{
			{RelPath: "cfg", Content: []byte("old-recovery"), Mode: 0o644},
		}
	case ScenarioCounterexample:
		// No pre-existing target: the installer creates newfile=v1.
		return nil
	case "package":
		// Demo package state: cases.json is an old install (overwrite path),
		// config/ already exists with a legacy file (preexisting directory).
		return []SeedFile{
			{RelPath: "cases.json", Content: []byte("{\"app\":\"demo\",\"version\":\"0.9.0\",\"note\":\"old install\"}\n"), Mode: 0o640},
			{RelPath: "config", Dir: true, Mode: 0o755},
			{RelPath: "config/legacy.ini", Content: []byte("[legacy]\nkeep=true\n"), Mode: 0o644},
		}
	default:
		return nil
	}
}

// ApplySeed writes the seed state into the layout (real filesystem ops).
func ApplySeed(l *Layout, name string) error {
	for _, sf := range ScenarioSeed(name) {
		abs, err := l.TargetJoin(sf.RelPath)
		if err != nil {
			return err
		}
		if sf.Dir {
			if err := os.MkdirAll(abs, os.FileMode(sf.Mode)); err != nil {
				return fmt.Errorf("创建种子目录 %s: %w", sf.RelPath, err)
			}
			continue
		}
		mode := os.FileMode(sf.Mode)
		if mode == 0 {
			mode = 0o644
		}
		if err := atomicWriteFile(abs, sf.Content, mode); err != nil {
			return fmt.Errorf("写入种子文件 %s: %w", sf.RelPath, err)
		}
	}
	return nil
}

// BuildScenarioPlan builds the concrete equivalent of the abstract action
// scripts in materials/cases.json.
func BuildScenarioPlan(name string, now time.Time) (*Plan, error) {
	p := &Plan{Mode: "scenario", Scenario: name, CreatedAt: now}
	switch name {
	case ScenarioNormal:
		p.Title = "案例一：正常安装 + 可控失败 → 反序回滚"
		p.Steps = []*Action{
			{
				ID: "backup-cfg", Seq: 1, Kind: KindBackup, RelPath: "cfg",
				Title: "备份现有 cfg（等价动作 backup:cfg）",
			},
			{
				ID: "write-cfg", Seq: 2, Kind: KindOverwrite, RelPath: "cfg",
				Title: "写入 cfg=new（等价动作 write:cfg=new，覆盖旧文件）",
				Content: []byte("new"), Mode: 0o644,
			},
			{
				ID: "fail-point", Seq: 3, Kind: KindFailPoint,
				Title: "可控失败点 fail：模拟某一步写入失败",
			},
		}
	case ScenarioCounterexample:
		p.Title = "案例二：新文件被外部程序改写 → 取消回滚必须保留冲突修改"
		p.Steps = []*Action{
			{
				ID: "write-newfile", Seq: 1, Kind: KindWriteNew, RelPath: "newfile",
				Title: "创建 newfile=v1（等价动作 write:newfile=v1）",
				Content: []byte("v1"), Mode: 0o644,
			},
			// The abstract "external:newfile=v2" is provided as the
			// /api/debug/external-modify action (UI button / CLI command),
			// which writes v2 through a bypassing path and records an event.
			// The abstract "cancel" is the cancel control.
		}
	case ScenarioRecovery:
		p.Title = "案例三：在 step2 后模拟进程中断 → 重启按日志恢复"
		p.Steps = []*Action{
			{
				ID: "step1", Seq: 1, Kind: KindWriteNew, RelPath: "welcome.txt",
				Title: "step1：创建 welcome.txt",
				Content: []byte("welcome-step1\n"), Mode: 0o644,
			},
			{
				ID: "step2", Seq: 2, Kind: KindOverwrite, RelPath: "cfg",
				Title: "step2：覆盖 cfg（journal 标记 step2-complete）",
				Content: []byte("step2-new"), Mode: 0o644,
			},
			{
				ID: "step3", Seq: 3, Kind: KindMkdir, RelPath: "modules",
				Title: "step3：创建 modules/ 目录",
			},
			{
				ID: "step4", Seq: 4, Kind: KindConfig, RelPath: "config/app.json",
				Title: "step4：生成 config/app.json 配置",
				Content: mustConfigJSON(now, "recovery-demo"), Mode: 0o644,
			},
		}
	default:
		return nil, fmt.Errorf("未知演示场景: %q", name)
	}
	return p, nil
}

// BuildPackagePlan builds the real installer plan from the materials manifest:
// every verified payload is installed into target/, an additional generated
// config step is appended, and directory steps make new vs preexisting dirs
// explicit. Classification (new / overwrite) is decided from the current
// target filesystem state.
func BuildPackagePlan(pkg *PackageDTO, l *Layout, now time.Time) (*Plan, error) {
	if pkg == nil {
		return nil, fmt.Errorf("安装包清单未加载")
	}
	if !pkg.AllVerified {
		return nil, fmt.Errorf("安装包完整性校验未通过，拒绝生成计划")
	}
	p := &Plan{Mode: "package", Title: "内网桌面应用安装（材料包 materials/ + manifest.json，离线）", CreatedAt: now}
	seq := 0
	add := func(st *Action) {
		seq++
		st.Seq = seq
		if st.ID == "" {
			st.ID = fmt.Sprintf("step-%d", seq)
		}
		p.Steps = append(p.Steps, st)
	}

	// config/ may already exist in a seeded demo; the executor records
	// PreExists and rollback will preserve it.
	add(&Action{ID: "mkdir-config", Kind: KindMkdir, RelPath: "config", Title: "准备配置目录 config/（已存在则原样保留）"})

	for _, e := range pkg.Entries {
		data, err := os.ReadFile(e.SourcePath)
		if err != nil {
			return nil, err
		}
		rel := e.InstallRel
		st := &Action{
			ID:      "pkg-" + sanitizeToken(rel),
			RelPath: rel,
			Content: data,
			Mode:    0o644,
		}
		abs, err := l.TargetJoin(rel)
		if err == nil {
			if info, err := os.Lstat(abs); err == nil {
				if info.Mode().IsRegular() {
					st.Kind = KindOverwrite
					st.PreExists = true
					st.PreMode = uint32(info.Mode().Perm())
					st.PreSize = info.Size()
					if b, err := os.ReadFile(abs); err == nil {
						st.PreSHA = sha256Bytes(b)
					}
					st.Title = fmt.Sprintf("覆盖旧文件 %s（先备份原字节与权限，备份计入磁盘需求）", rel)
				} else {
					return nil, fmt.Errorf("目标路径 %s 已存在且不是普通文件", rel)
				}
			} else if os.IsNotExist(err) {
				st.Kind = KindWriteNew
				st.Title = fmt.Sprintf("新建文件 %s（来自清单 %s，sha256 已校验）", rel, e.Path)
			} else {
				return nil, err
			}
		} else {
			return nil, err
		}
		add(st)
	}

	installID := fmt.Sprintf("iw-%d-%s", now.Unix(), randHex(4))
	cfg := map[string]any{
		"app":         "内网桌面演示应用",
		"version":     "1.0.0-demo",
		"installId":   installID,
		"package":     "materials/manifest.json",
		"offline":     true,
		"generatedAt": now.UTC().Format(time.RFC3339),
		"components":  []string{"cases.json", "requirements.md"},
		"sandboxRoot": l.Root,
	}
	cfgBytes, _ := json.MarshalIndent(cfg, "", "  ")
	add(&Action{
		ID:      "gen-app-config",
		Kind:    KindConfig,
		RelPath: "config/app.json",
		Content: append(cfgBytes, '\n'),
		Mode:    0o644,
		Title:   "生成配置 config/app.json（写入安装参数，属于生成配置而非覆盖材料）",
	})

	add(&Action{ID: "mkdir-app", Kind: KindMkdir, RelPath: "app", Title: "创建应用目录 app/（本次新建；回滚时仅删除本运行创建的空目录）"})
	return p, nil
}

func mustConfigJSON(now time.Time, scenario string) []byte {
	b, _ := json.MarshalIndent(map[string]any{
		"scenario":    scenario,
		"generatedAt": now.UTC().Format(time.RFC3339),
		"offline":     true,
	}, "", "  ")
	return append(b, '\n')
}
