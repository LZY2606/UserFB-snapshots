package patch

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"time"
)

// ApplyRequest is the input for applying a reviewed patch session.
type ApplyRequest struct {
	BasePath  string    `json:"basePath"`
	WorkPath  string    `json:"workPath"`
	PatchPath string    `json:"patchPath"`
	Choices   ChoiceMap `json:"choices"` // hunk index -> chosen candidate start line
	StateDir  string    `json:"stateDir"`
}

// Receipt is returned by Apply and Undo, including domain rejections
// (which are not Go errors so callers can render the plan).
type Receipt struct {
	OK             bool        `json:"ok"`
	Code           string      `json:"code,omitempty"` // overlap|ambiguous|unmatched|error|no-backup
	Message        string      `json:"message,omitempty"`
	WorkPath       string      `json:"workPath,omitempty"`
	BeforeSHA256   string      `json:"beforeSha256,omitempty"`
	AfterSHA256    string      `json:"afterSha256,omitempty"`
	BackupPath     string      `json:"backupPath,omitempty"`
	FinalIntervals []Candidate `json:"finalIntervals,omitempty"`
	Plan           *Plan       `json:"plan,omitempty"`
}

type backupEntry struct {
	WorkPath   string `json:"workPath"`
	BackupFile string `json:"backupFile"`
	SHA256     string `json:"sha256"`
	Mode       uint32 `json:"mode"`
	CreatedAt  string `json:"createdAt"`
}

type manifest struct {
	Entries map[string]backupEntry `json:"entries"`
}

// LoadSession reads the three input files and parses the patch.
func LoadSession(basePath, workPath, patchPath string) (baseBytes, workBytes []byte, pf *PatchFile, err error) {
	baseBytes, err = os.ReadFile(basePath)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("读取基线文件 %s: %w", basePath, err)
	}
	workBytes, err = os.ReadFile(workPath)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("读取工作副本 %s: %w", workPath, err)
	}
	patchBytes, err := os.ReadFile(patchPath)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("读取补丁文件 %s: %w", patchPath, err)
	}
	pf, err = ParsePatch(patchBytes)
	if err != nil {
		return nil, nil, nil, err
	}
	return baseBytes, workBytes, pf, nil
}

// Analyze loads a session and builds the review plan.
func Analyze(req ApplyRequest) (*Plan, error) {
	baseBytes, workBytes, pf, err := LoadSession(req.BasePath, req.WorkPath, req.PatchPath)
	if err != nil {
		return nil, err
	}
	return BuildPlan(baseBytes, workBytes, pf, req.Choices), nil
}

// Apply validates the plan against the same initial work copy, rejects
// overlapping batches as a whole, backs up the original bytes once, and
// writes the result atomically (temp file + rename in the same directory).
func Apply(req ApplyRequest) (*Receipt, error) {
	baseBytes, workBytes, pf, err := LoadSession(req.BasePath, req.WorkPath, req.PatchPath)
	if err != nil {
		return &Receipt{OK: false, Code: "error", Message: err.Error()}, nil
	}
	plan := BuildPlan(baseBytes, workBytes, pf, req.Choices)
	rec := &Receipt{Plan: plan, WorkPath: req.WorkPath, BeforeSHA256: plan.WorkSHA256}

	if len(plan.Overlaps) > 0 {
		rec.Code = "overlap"
		rec.Message = "补丁块在同一个初始工作副本上的目标区间重叠，整批拒绝，未写入任何字节"
		return rec, nil
	}
	for _, hp := range plan.HunkPlans {
		if hp.Status == "ambiguous" {
			rec.Code = "ambiguous"
			rec.Message = fmt.Sprintf("补丁块 #%d 存在多个合理位置，需要用户选择后才能确认写入", hp.Index+1)
			return rec, nil
		}
		if hp.Status != "resolved" {
			rec.Code = "unmatched"
			rec.Message = fmt.Sprintf("补丁块 #%d 无法定位：%s", hp.Index+1, hp.Message)
			return rec, nil
		}
	}

	stateDir := req.StateDir
	if stateDir == "" {
		stateDir = filepath.Join(os.TempDir(), "patchreview-state")
	}
	entry, err := EnsureBackup(req.WorkPath, workBytes, stateDir)
	if err != nil {
		return &Receipt{OK: false, Code: "error", Message: "创建撤销备份失败: " + err.Error(), Plan: plan}, nil
	}
	rec.BackupPath = entry.BackupFile

	result := RenderResultBytes(workBytes, plan.HunkPlans)
	mode := entry.Mode
	if mode == 0 {
		mode = 0o644
	}
	if err := AtomicWriteFile(req.WorkPath, result, os.FileMode(mode)); err != nil {
		return &Receipt{OK: false, Code: "error", Message: "原子写入失败: " + err.Error(), Plan: plan, BackupPath: entry.BackupFile}, nil
	}
	rec.OK = true
	rec.AfterSHA256 = SHA256Hex(result)
	rec.FinalIntervals = plan.FinalIntervals
	return rec, nil
}

// Undo restores the original work-copy bytes captured before the first
// apply for this path. The restore itself is atomic.
func Undo(workPath, stateDir string) (*Receipt, error) {
	if stateDir == "" {
		stateDir = filepath.Join(os.TempDir(), "patchreview-state")
	}
	key, err := StateKey(workPath)
	if err != nil {
		return &Receipt{OK: false, Code: "error", Message: err.Error()}, nil
	}
	mf, err := loadManifest(stateDir)
	if err != nil {
		return &Receipt{OK: false, Code: "error", Message: err.Error()}, nil
	}
	entry, ok := mf.Entries[key]
	if !ok {
		return &Receipt{OK: false, Code: "no-backup", Message: "没有该工作副本的撤销备份（可能已经撤销过或尚未应用）", WorkPath: workPath}, nil
	}
	backupBytes, err := os.ReadFile(entry.BackupFile)
	if err != nil {
		return &Receipt{OK: false, Code: "no-backup", Message: "备份文件不可读: " + err.Error(), WorkPath: workPath}, nil
	}
	mode := os.FileMode(entry.Mode)
	if mode == 0 {
		mode = 0o644
	}
	if err := AtomicWriteFile(workPath, backupBytes, mode); err != nil {
		return &Receipt{OK: false, Code: "error", Message: "撤销写入失败: " + err.Error(), WorkPath: workPath}, nil
	}
	delete(mf.Entries, key)
	if err := saveManifest(stateDir, mf); err != nil {
		// Restore succeeded; losing the manifest entry bookkeeping is
		// reported but the bytes are already back.
		return &Receipt{OK: true, WorkPath: workPath, BeforeSHA256: entry.SHA256, Message: "已恢复原文件；清理备份记录失败: " + err.Error()}, nil
	}
	return &Receipt{OK: true, WorkPath: workPath, BeforeSHA256: entry.SHA256, AfterSHA256: SHA256Hex(backupBytes)}, nil
}

// EnsureBackup stores the pristine original bytes for workPath unless a
// backup already exists (the first apply wins, so repeated applies never
// overwrite the undo point).
func EnsureBackup(workPath string, original []byte, stateDir string) (backupEntry, error) {
	key, err := StateKey(workPath)
	if err != nil {
		return backupEntry{}, err
	}
	if err := os.MkdirAll(stateDir, 0o755); err != nil {
		return backupEntry{}, err
	}
	mf, err := loadManifest(stateDir)
	if err != nil {
		return backupEntry{}, err
	}
	if existing, ok := mf.Entries[key]; ok {
		if _, err := os.Stat(existing.BackupFile); err == nil {
			return existing, nil
		}
	}

	abs, _ := filepath.Abs(workPath)
	st, err := os.Stat(workPath)
	mode := uint32(0o644)
	if err == nil {
		mode = uint32(st.Mode().Perm())
	}
	backupFile := filepath.Join(stateDir, key+".orig")
	if err := AtomicWriteFile(backupFile, original, 0o600); err != nil {
		return backupEntry{}, err
	}
	entry := backupEntry{
		WorkPath:   abs,
		BackupFile: backupFile,
		SHA256:     SHA256Hex(original),
		Mode:       mode,
		CreatedAt:  time.Now().UTC().Format(time.RFC3339),
	}
	mf.Entries[key] = entry
	if err := saveManifest(stateDir, mf); err != nil {
		return backupEntry{}, err
	}
	return entry, nil
}

// StateKey derives a stable manifest key from the absolute work path.
func StateKey(workPath string) (string, error) {
	abs, err := filepath.Abs(workPath)
	if err != nil {
		return "", err
	}
	return SHA256Hex([]byte(abs))[:16], nil
}

func loadManifest(stateDir string) (*manifest, error) {
	mf := &manifest{Entries: map[string]backupEntry{}}
	data, err := os.ReadFile(filepath.Join(stateDir, "manifest.json"))
	if os.IsNotExist(err) {
		return mf, nil
	}
	if err != nil {
		return nil, err
	}
	if len(data) == 0 {
		return mf, nil
	}
	if err := json.Unmarshal(data, mf); err != nil {
		return nil, fmt.Errorf("备份清单损坏: %w", err)
	}
	if mf.Entries == nil {
		mf.Entries = map[string]backupEntry{}
	}
	return mf, nil
}

func saveManifest(stateDir string, mf *manifest) error {
	data, err := json.MarshalIndent(mf, "", "  ")
	if err != nil {
		return err
	}
	return AtomicWriteFile(filepath.Join(stateDir, "manifest.json"), data, 0o644)
}

// AtomicWriteFile writes data to a temp file in dst's directory, fsyncs
// it, and renames it over dst so readers never see a partial file.
func AtomicWriteFile(dst string, data []byte, mode os.FileMode) error {
	dir := filepath.Dir(dst)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".patchreview-tmp-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	cleanup := func() { _ = os.Remove(tmpName) }
	if mode != 0 {
		_ = tmp.Chmod(mode)
	}
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		cleanup()
		return err
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		cleanup()
		return err
	}
	if err := tmp.Close(); err != nil {
		cleanup()
		return err
	}
	if err := os.Rename(tmpName, dst); err != nil {
		cleanup()
		return err
	}
	return nil
}

// SortedBackupKeys is a test/debug helper.
func SortedBackupKeys(mf *manifest) []string {
	keys := make([]string, 0, len(mf.Entries))
	for k := range mf.Entries {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	return keys
}
