package debuglab

import "fmt"

// Action 是一条可保存、可重放的调试动作（JSON 可序列化）。
// 浏览器录制的每个用户操作、内置脚本与 checks.mjs 都使用同一协议。
type Action struct {
	Seq       int    `json:"seq,omitempty"`
	Type      string `json:"type"`                // load|addBreakpoint|removeBreakpoint|step|replaceFunction|rebindBreakpoint
	Source    string `json:"source,omitempty"`    // load / replaceFunction 的源码
	ID        string `json:"id,omitempty"`        // 断点 ID（add/remove）
	FnName    string `json:"fnName,omitempty"`    // 函数名；主程序为 "$main"
	Line      int    `json:"line,omitempty"`      // 版本源码中的 1-based 行
	VersionID string `json:"versionId,omitempty"` // 显式版本（帧视图断点）
	Mode      string `json:"mode,omitempty"`      // into|over|out|continue
	Name      string `json:"name,omitempty"`      // replaceFunction 的目标函数名
	BPID      string `json:"bpId,omitempty"`      // rebindBreakpoint 的断点 ID
}

// ActionResult 是单条动作的执行结果。
type ActionResult struct {
	OK      bool           `json:"ok"`
	Message string         `json:"message,omitempty"`
	Replace *ReplaceReport `json:"replace,omitempty"`
	BP      *BPView        `json:"bp,omitempty"`
}

// TraceEntry 是回放轨迹中的一步：动作 + 结果 + 动作后的完整快照。
type TraceEntry struct {
	Seq      int           `json:"seq"`
	Type     string        `json:"type"`
	Result   *ActionResult `json:"result,omitempty"`
	Snapshot *SnapshotDTO  `json:"snapshot"`
	Error    string        `json:"error,omitempty"`
}

// Report 是整份动作日志的回放报告。
type Report struct {
	OK      bool         `json:"ok"`
	Actions int          `json:"actions"`
	Trace   []TraceEntry `json:"trace"`
	Final   *SnapshotDTO `json:"final"`
}

// ApplyAction 在会话上执行一条动作。业务失败（如替换源码语法错误）
// 通过 Result.OK=false 表达，不返回 Go error；协议级错误才返回 error。
func (s *Session) ApplyAction(a Action) (*ActionResult, error) {
	switch a.Type {
	case "load":
		if err := s.Load(a.Source); err != nil {
			return &ActionResult{OK: false, Message: err.Error()}, nil
		}
		return &ActionResult{OK: true}, nil

	case "addBreakpoint":
		bp, err := s.AddBreakpoint(a.ID, a.FnName, a.VersionID, a.Line)
		if err != nil {
			return &ActionResult{OK: false, Message: err.Error()}, nil
		}
		return &ActionResult{OK: true, BP: bpView(s, bp)}, nil

	case "removeBreakpoint":
		s.RemoveBreakpoint(a.ID)
		return &ActionResult{OK: true}, nil

	case "step":
		s.Step(a.Mode)
		return &ActionResult{OK: true}, nil

	case "replaceFunction":
		rep := s.ReplaceFunction(a.Name, a.Source)
		return &ActionResult{OK: rep.OK, Message: rep.Error, Replace: rep}, nil

	case "rebindBreakpoint":
		bp, err := s.RebindBreakpoint(a.BPID, a.FnName, a.VersionID, a.Line)
		if err != nil {
			return &ActionResult{OK: false, Message: err.Error()}, nil
		}
		return &ActionResult{OK: true, BP: bpView(s, bp)}, nil

	default:
		return nil, fmt.Errorf("未知调试动作类型 %q", a.Type)
	}
}

func bpView(s *Session, bp *Breakpoint) *BPView {
	ord := 0
	if v := s.FindVersion(bp.VersionID); v != nil {
		ord = v.Ordinal
	}
	return &BPView{
		ID: bp.ID, FnName: bp.FnName, VersionID: bp.VersionID, Ordinal: ord,
		Line: bp.Line, Key: bp.Key, Status: bp.Status, SuspendReason: bp.SuspendReason,
	}
}

// Replay 在全新会话上按顺序重放动作，返回逐步轨迹与最终快照。
// 回放是确定性的：不使用时钟、随机数或网络。
func Replay(actions []Action) *Report {
	s := &Session{Versions: map[string][]*Version{}}
	rep := &Report{OK: true, Actions: len(actions), Trace: []TraceEntry{}}
	for i, a := range actions {
		if a.Seq == 0 {
			a.Seq = i + 1
		}
		entry := TraceEntry{Seq: a.Seq, Type: a.Type}
		res, err := s.ApplyAction(a)
		if err != nil {
			rep.OK = false
			entry.Error = err.Error()
		} else {
			entry.Result = res
		}
		entry.Snapshot = s.Snapshot()
		rep.Trace = append(rep.Trace, entry)
	}
	rep.Final = s.Snapshot()
	return rep
}

// ActionLog 是保存到磁盘/导出的动作日志格式。
type ActionLog struct {
	Schema      string   `json:"schema"`
	Name        string   `json:"name"`
	Description string   `json:"description,omitempty"`
	Actions     []Action `json:"actions"`
}
