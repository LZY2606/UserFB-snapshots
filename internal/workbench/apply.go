package workbench

import (
	"fmt"
	"os"
	"path/filepath"
)

// StepReport 是单步提交结果。
type StepReport struct {
	Order  int    `json:"order"`
	Kind   string `json:"kind"` // file | document
	Path   string `json:"path"`
	Bytes  int    `json:"bytes"`
	SHA256 string `json:"sha256"`
}

// ApplyReport 是一次计划执行的完整报告（含回滚动作）。
type ApplyReport struct {
	ApprovalID string       `json:"approvalId"`
	OK         bool         `json:"ok"`
	Steps      []StepReport `json:"steps"`
	Rollback   []string     `json:"rollback,omitempty"`
	Error      string       `json:"error,omitempty"`
	FailedStep int          `json:"failedStep,omitempty"`
}

// FaultHook 用于测试注入提交故障：在第 step 步 rename 前调用，返回错误即模拟该步失败。
// 生产服务器不设置它。
type FaultHook func(step int, desc string) error

// Applier 按冻结计划执行事务：先备份与暂存，再按“文件先、文档最后”的顺序
// 同目录原子改名；任何一步失败都逆向回滚已提交步骤，保证不发布半份修改。
type Applier struct {
	Store     *Store
	Audit     *AuditLog
	FaultHook FaultHook
}

// NewApplier 创建执行器。
func NewApplier(st *Store, audit *AuditLog) *Applier {
	return &Applier{Store: st, Audit: audit}
}

type commitItem struct {
	kind    string
	rel     string
	abs     string
	stage   string
	backup  string
	existed bool
	bytes   int
	sha     string
}

// Apply 执行批准记录中的冻结计划。不解析宏、不重新计算任何效果。
func (a *Applier) Apply(rec *ApprovalRecord) (*ApplyReport, error) {
	rep := &ApplyReport{ApprovalID: rec.ID}
	if rec.Plan == nil {
		rep.Error = "批准记录缺少冻结计划"
		return rep, nil
	}
	plan := rec.Plan
	txDir := filepath.Join(a.Store.TxDir(), rec.ID)
	backupDir := filepath.Join(a.Store.BackupsDir(), rec.ID)
	_ = os.RemoveAll(txDir) // 清理上次失败的暂存
	if err := os.MkdirAll(txDir, 0o755); err != nil {
		rep.Error = "创建事务目录失败：" + err.Error()
		return rep, nil
	}
	if err := os.MkdirAll(backupDir, 0o755); err != nil {
		rep.Error = "创建备份目录失败：" + err.Error()
		return rep, nil
	}

	docPath := a.Store.DocPath()
	docBackup := filepath.Join(backupDir, "doc.json")
	// 备份当前源文档（发布失败时据此恢复）。
	if err := CopyFile(docPath, docBackup); err != nil {
		rep.Error = "备份源文档失败，已中止执行：" + err.Error()
		return rep, nil
	}

	// 1) 暂存文档新内容（与计划中 DocAfterContent 逐字节一致）。
	docStage := filepath.Join(txDir, "doc.stage")
	if err := AtomicWriteFile(docStage, []byte(plan.DocAfterContent), 0o644); err != nil {
		rep.Error = "暂存文档失败：" + err.Error()
		return rep, nil
	}

	// 2) 为每个文件输出准备暂存与备份，并创建目标父目录。
	createdDirs := map[string]bool{}
	items := make([]commitItem, 0, len(plan.FileWrites))
	for _, f := range plan.FileWrites {
		abs := filepath.Join(a.Store.Root, f.Path)
		parent := filepath.Dir(abs)
		if fi, err := os.Stat(parent); err != nil {
			if os.IsNotExist(err) {
				if mkErr := os.MkdirAll(parent, 0o755); mkErr != nil {
					rep.Error = fmt.Sprintf("创建输出目录 %s 失败：%v", filepath.ToSlash(parent), mkErr)
					return rep, nil
				}
				createdDirs[parent] = true
			} else {
				rep.Error = fmt.Sprintf("检查输出目录 %s 失败：%v", filepath.ToSlash(parent), err)
				return rep, nil
			}
		} else if !fi.IsDir() {
			rep.Error = fmt.Sprintf("输出路径的父级 %s 不是目录", filepath.ToSlash(parent))
			return rep, nil
		}

		stage := filepath.Join(txDir, fmt.Sprintf("file-%d.stage", f.Index))
		if err := AtomicWriteFile(stage, []byte(f.Content), 0o644); err != nil {
			rep.Error = fmt.Sprintf("暂存文件 %s 失败：%v", f.Path, err)
			return rep, nil
		}
		item := commitItem{
			kind: "file", rel: f.Path, abs: abs, stage: stage,
			bytes: f.Bytes, sha: f.AfterSHA256,
		}
		if fi, err := os.Lstat(abs); err == nil && !fi.IsDir() {
			item.existed = true
			item.backup = filepath.Join(backupDir, fmt.Sprintf("file-%d.bak", f.Index))
			if err := CopyFile(abs, item.backup); err != nil {
				rep.Error = fmt.Sprintf("备份已有目标 %s 失败：%v", f.Path, err)
				return rep, nil
			}
		}
		items = append(items, item)
	}

	// 3) 提交阶段：文件先逐一原子改名，文档最后同目录原子改名（发布点）。
	committed := make([]commitItem, 0, len(items)+1)
	step := 0
	fail := func(stepAt int, desc string, cause error) *ApplyReport {
		rep.FailedStep = stepAt
		rep.Error = fmt.Sprintf("第 %d 步（%s）提交失败：%v；已回滚", stepAt, desc, cause)
		a.rollback(rep, committed, docBackup, docPath, createdDirs)
		return rep
	}

	for i := range items {
		it := items[i]
		desc := "写入文件 " + it.rel
		if a.FaultHook != nil {
			if err := a.FaultHook(step, desc); err != nil {
				return fail(step, desc, err), nil
			}
		}
		if err := os.Rename(it.stage, it.abs); err != nil {
			return fail(step, desc, err), nil
		}
		syncDirBestEffort(filepath.Dir(it.abs))
		rep.Steps = append(rep.Steps, StepReport{Order: step, Kind: "file", Path: it.rel, Bytes: it.bytes, SHA256: it.sha})
		committed = append(committed, it)
		step++
	}

	// 文档发布是最后一步：同目录原子改名。
	docDesc := "发布源文档 " + plan.DocPath
	if a.FaultHook != nil {
		if err := a.FaultHook(step, docDesc); err != nil {
			return fail(step, docDesc, err), nil
		}
	}
	if err := os.Rename(docStage, docPath); err != nil {
		return fail(step, docDesc, err), nil
	}
	syncDirBestEffort(filepath.Dir(docPath))
	rep.Steps = append(rep.Steps, StepReport{
		Order: step, Kind: "document", Path: plan.DocPath,
		Bytes: len(plan.DocAfterContent), SHA256: plan.DocAfterSHA256,
	})
	committed = append(committed, commitItem{kind: "document", rel: plan.DocPath, abs: docPath})

	// 4) 成功：清理暂存与事务目录（备份保留作为证据/恢复来源）。
	_ = os.RemoveAll(txDir)
	rep.OK = true
	return rep, nil
}

// rollback 逆向撤销已提交的改名，恢复到执行前状态。
func (a *Applier) rollback(rep *ApplyReport, committed []commitItem, docBackup, docPath string, createdDirs map[string]bool) {
	// 逆序处理文件提交。
	for i := len(committed) - 1; i >= 0; i-- {
		it := committed[i]
		if it.kind == "document" {
			// 文档改名失败或后续出错时，用备份原子恢复源文档。
			if _, err := os.Stat(docBackup); err == nil {
				if err := os.Rename(docBackup, docPath); err == nil {
					rep.Rollback = append(rep.Rollback, "已从备份恢复源文档 doc.json")
				} else {
					rep.Rollback = append(rep.Rollback, "警告：源文档恢复失败："+err.Error())
				}
			}
			continue
		}
		if it.existed && it.backup != "" {
			if err := os.Rename(it.backup, it.abs); err == nil {
				rep.Rollback = append(rep.Rollback, "已恢复原有文件 "+it.rel)
			} else {
				rep.Rollback = append(rep.Rollback, "警告：恢复 "+it.rel+" 失败："+err.Error())
			}
		} else {
			if err := os.Remove(it.abs); err == nil {
				rep.Rollback = append(rep.Rollback, "已删除本次新建文件 "+it.rel)
			}
		}
	}
	// 清理本次创建的空目录（尽力而为）。
	for dir := range createdDirs {
		_ = os.Remove(dir)
	}
}
