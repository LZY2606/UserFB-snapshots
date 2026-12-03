package wb

import (
	"fmt"
	"os"
	"path/filepath"
	"time"

	"docmacro/internal/macro"
)

// publishTarget 是一个待发布的文件目标。
type publishTarget struct {
	Kind     string // file | document
	RelPath  string
	AbsPath  string
	Data     []byte
	SHA256   string
	TempPath string
}

// executePlan 只回放已批准计划中的具体操作，绝不重新解释宏。
//
// 提交顺序：先把所有输出文件与新文档字节写到同目录临时文件（暂存阶段
// 不触碰任何既有目标）；随后依次改名发布输出（输出均为新文件）；
// 源文档最后通过同目录原子改名发布。任一环节失败：清理临时文件，
// 并删除本次已发布的新输出（输出仅限新文件，无需恢复旧版本），
// 源文档的原子改名要么完成要么不发生，因此不会发布半份文档修改。
func (s *Server) executePlan(p *PlanRecord) *ExecResult {
	res := &ExecResult{
		OK:        false,
		Results:   []OpResult{},
		StartedAt: time.Now(),
	}
	defer func() { res.FinishedAt = time.Now() }()

	docRel := p.DocRelPath
	if docRel == "" {
		docRel = DefaultDocumentRel
	}
	docAbs := filepath.Join(s.WS, filepath.FromSlash(docRel))

	// 1) 重新校验每个输出路径与内容哈希（执行阶段的纵深防御）。
	targets := make([]publishTarget, 0, len(p.Writes)+1)
	for i := range p.Writes {
		w := p.Writes[i]
		cleanRel, abs, iss := macro.CheckWriteTargetAt(s.WS, docRel, w.RelPath, w.Line)
		if iss != nil {
			res.Error = fmt.Sprintf("执行前路径复核失败：%s（%s）", iss.Message, iss.Code)
			return res
		}
		if cleanRel != w.RelPath {
			res.Error = fmt.Sprintf("计划路径 %s 与归一化结果 %s 不一致，拒绝执行", w.RelPath, cleanRel)
			return res
		}
		if SHA256Hex(w.Content) != w.SHA256 || w.SHA256 != expectedWriteHash(p, i) {
			res.Error = "计划内容哈希校验失败，计划可能已被篡改"
			return res
		}
		if _, err := os.Lstat(abs); err == nil {
			res.Error = "输出目标已存在，违反“输出仅限新文件”：" + w.RelPath
			return res
		} else if !os.IsNotExist(err) {
			res.Error = "输出目标状态不可读：" + err.Error()
			return res
		}
		targets = append(targets, publishTarget{
			Kind: "file", RelPath: w.RelPath, AbsPath: abs,
			Data: w.Content, SHA256: w.SHA256,
		})
	}

	docData := append([]byte(nil), p.ResultDocument...)
	if len(docData) == 0 {
		res.Error = "计划缺少结果文档字节"
		return res
	}
	docHash := SHA256Hex(docData)
	if p.ResultDocHash != "" && p.ResultDocHash != docHash {
		res.Error = "结果文档哈希与计划绑定不一致"
		return res
	}
	targets = append(targets, publishTarget{
		Kind: "document", RelPath: docRel, AbsPath: docAbs,
		Data: docData, SHA256: docHash,
	})

	// 2) 暂存阶段：为每个目标在同目录写临时文件。此阶段不改名任何目标。
	for i := range targets {
		t := &targets[i]
		tmp, err := stageTemp(t.AbsPath, t.Data)
		if err != nil {
			cleanupTemps(targets)
			res.Error = "暂存输出失败：" + err.Error()
			return res
		}
		t.TempPath = tmp
	}

	// 3) 提交输出文件（文档排在最后）。
	committed := make([]int, 0, len(targets))
	docIndex := len(targets) - 1
	for i := 0; i < docIndex; i++ {
		t := &targets[i]
		if err := renameFn(t.TempPath, t.AbsPath); err != nil {
			cleanupTemps(targets)
			rollbackNewFiles(targets, committed)
			res.RolledBack = len(committed) > 0
			res.Error = fmt.Sprintf("发布文件 %s 失败：%v", t.RelPath, err)
			return res
		}
		t.TempPath = ""
		committed = append(committed, i)
	}

	// 4) 源文档同目录原子改名（最后一步；读者只会看到旧文档或完整新文档）。
	docTarget := &targets[docIndex]
	if err := renameFn(docTarget.TempPath, docTarget.AbsPath); err != nil {
		docTarget.TempPath = ""
		cleanupTemps(targets)
		rollbackNewFiles(targets, committed)
		res.RolledBack = len(committed) > 0
		res.Error = "原子发布源文档失败：" + err.Error()
		return res
	}
	docTarget.TempPath = ""

	// 5) 组装逐项结果（字段修改来自计划，文件与文档来自提交）。
	for _, ch := range p.FieldChanges {
		res.Results = append(res.Results, OpResult{
			Seq: ch.Seq, Kind: "field", Target: ch.Field, OK: true,
			Detail: ch.OldText + " → " + ch.NewText,
		})
	}
	for i, w := range p.Writes {
		res.Results = append(res.Results, OpResult{
			Seq: w.Seq, Kind: "file", Target: w.RelPath, OK: true,
			Detail: fmt.Sprintf("%d 字节", w.Size), SHA256: w.SHA256, Size: w.Size,
		})
		_ = i
	}
	res.Results = append(res.Results, OpResult{
		Seq: 0, Kind: "document", Target: docRel, OK: true,
		Detail: "源文档已同目录原子改名发布", SHA256: docHash, Size: len(docData),
	})

	res.OK = true
	res.Committed = true
	res.DocumentSHA256 = docHash
	return res
}

// expectedWriteHash 从计划 Ops 中找到对应 write 操作的哈希做交叉核对。
func expectedWriteHash(p *PlanRecord, idx int) string {
	writeIdx := 0
	for _, op := range p.Ops {
		if op.Kind == "write-file" && op.Write != nil {
			if writeIdx == idx {
				return op.Write.SHA256
			}
			writeIdx++
		}
	}
	return ""
}

// stageTemp 在目标同目录创建临时文件并写入完整内容。
func stageTemp(absTarget string, data []byte) (string, error) {
	dir := filepath.Dir(absTarget)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", err
	}
	suffix, err := randHex(8)
	if err != nil {
		return "", err
	}
	tmp := filepath.Join(dir, "."+filepath.Base(absTarget)+".tmp-wb-"+suffix)
	if err := os.WriteFile(tmp, data, 0o644); err != nil {
		return "", err
	}
	return tmp, nil
}

func cleanupTemps(targets []publishTarget) {
	for _, t := range targets {
		if t.TempPath != "" {
			_ = os.Remove(t.TempPath)
		}
	}
}

// rollbackNewFiles 删除本次已经改名发布的“全新”输出文件。
func rollbackNewFiles(targets []publishTarget, committed []int) {
	for _, i := range committed {
		_ = os.Remove(targets[i].AbsPath)
	}
}

// renameFn 是 os.Rename 的间接引用，便于测试注入失败。
var renameFn = os.Rename
