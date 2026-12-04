package wizard

import (
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"
)

// LogHeadroom is the disk allowance for the atomic journal rewrites and the
// append-only event log.
const LogHeadroom int64 = 256 * 1024

// BuildPlan expands a package manifest into the fine-grained executable plan
// and computes the disk preview. All classification is based on the current
// state of the target root (read-only inspection). packageDir is the
// directory containing the manifest and payload sources.
func BuildPlan(root, packageDir string, pkg *PackageManifest) (*Plan, error) {
	rootAbs, err := filepath.Abs(root)
	if err != nil {
		return nil, err
	}
	p := &Plan{Root: rootAbs, Package: pkg, BuiltAt: time.Now()}
	var steps []*Step
	seq := 0
	nextSeq := func() int { seq++; return seq }

	addMkdir := func(rel string, label string) *Step {
		rel = filepath.ToSlash(filepath.Clean(rel))
		if rel == "." || rel == "" {
			return nil
		}
		s := &Step{ID: "mkdir:" + rel, Seq: nextSeq(), Kind: KindMkdir, Category: CatDir, Rel: rel, Label: label, Status: StepPending}
		if abs, err := SafeJoin(rootAbs, rel); err == nil {
			if info, err := os.Lstat(abs); err == nil {
				s.ExistsBefore = info.IsDir()
			}
		}
		steps = append(steps, s)
		return s
	}

	// Explicit manifest directories first (manifest order), then every parent
	// directory implied by a target path that is not already covered.
	dirSeen := map[string]bool{}
	for _, d := range pkg.Dirs {
		rel := filepath.ToSlash(filepath.Clean(d))
		if dirSeen[rel] {
			continue
		}
		dirSeen[rel] = true
		addMkdir(rel, "创建目录 "+rel)
	}
	for _, f := range pkg.Files {
		parent := filepath.ToSlash(filepath.Dir(filepath.FromSlash(f.Target)))
		for parent != "." && parent != "/" {
			if !dirSeen[parent] {
				dirSeen[parent] = true
				addMkdir(parent, "创建目录 "+parent)
			}
			parent = filepath.ToSlash(filepath.Dir(filepath.FromSlash(parent)))
		}
	}
	// Stable ordering by depth then name so plans are deterministic.
	sort.SliceStable(steps, func(i, j int) bool {
		di := strings.Count(steps[i].Rel, "/")
		dj := strings.Count(steps[j].Rel, "/")
		if di != dj {
			return di < dj
		}
		return steps[i].Rel < steps[j].Rel
	})
	// Reassign sequence after sorting.
	for i, s := range steps {
		s.Seq = i + 1
	}
	seq = len(steps)

	var newContentBytes, backupBytes int64
	groupNew, groupOverwrite, groupConfig := []*Step{}, []*Step{}, []*Step{}

	for i := range pkg.Files {
		f := &pkg.Files[i]
		targetRel := filepath.ToSlash(filepath.Clean(f.Target))
		mode, err := parseMode(f.Mode)
		if err != nil {
			return nil, fmt.Errorf("entry %s: %w", f.ID, err)
		}

		// Resolve the exact bytes that will be written so the preview counts
		// rendered configs correctly.
		var payload []byte
		srcAbs, err := SafeJoin(packageDir, f.Path)
		if err != nil {
			return nil, err
		}
		payload, err = os.ReadFile(srcAbs)
		if err != nil {
			return nil, fmt.Errorf("read source %s: %w", f.Path, err)
		}
		if f.Template {
			payload = RenderTemplate(payload, f.Values)
		}
		newContentBytes += int64(len(payload))

		targetAbs, err := SafeJoin(rootAbs, targetRel)
		if err != nil {
			return nil, err
		}
		exists := false
		var sizeBefore int64
		var hashBefore string
		if info, err := os.Lstat(targetAbs); err == nil {
			exists = true
			sizeBefore = info.Size()
			if !info.Mode().IsRegular() {
				return nil, fmt.Errorf("target %s is not a regular file", targetRel)
			}
			hashBefore, err = SHA256File(targetAbs)
			if err != nil {
				return nil, err
			}
			backupBytes += sizeBefore
		}

		category := CatNew
		if f.Kind == "config" {
			category = CatConfig
		} else if exists {
			category = CatOverwrite
		}

		var backupStep *Step
		if exists {
			backupStep = &Step{
				ID: "backup:" + targetRel, Seq: seq + 1, Kind: KindBackup, Category: category,
				Rel: targetRel, Label: fmt.Sprintf("备份旧文件 %s（%d 字节）", targetRel, sizeBefore),
				Status: StepPending, ExistsBefore: true, SizeBefore: sizeBefore, HashBefore: hashBefore, BackupBytes: sizeBefore,
			}
			seq++
			steps = append(steps, backupStep)
		}

		writeStep := &Step{
			ID: "write:" + targetRel, Seq: seq + 1, Kind: KindWrite, Category: category,
			Rel: targetRel, Label: labelFor(category, targetRel),
			SourceRel: f.Path, Template: f.Template, Values: f.Values, Mode: mode,
			Status: StepPending, ExistsBefore: exists, SizeBefore: sizeBefore, HashBefore: hashBefore,
			PlannedBytes: int64(len(payload)),
		}
		if backupStep != nil {
			writeStep.BackupStepID = backupStep.ID
			backupStep.BackupFor = writeStep.ID
		}
		seq++
		steps = append(steps, writeStep)

		switch category {
		case CatNew:
			groupNew = append(groupNew, writeStep)
		case CatConfig:
			groupConfig = append(groupConfig, writeStep)
		case CatOverwrite:
			groupOverwrite = append(groupOverwrite, writeStep)
		}
	}

	p.Steps = steps
	p.Groups = PlanGroups{New: groupNew, Overwrite: groupOverwrite, Config: groupConfig, Dirs: []*Step{}}
	for _, s := range steps {
		if s.Kind == KindMkdir {
			p.Groups.Dirs = append(p.Groups.Dirs, s)
		}
	}

	stateBytes := dirSize(filepath.Join(rootAbs, StateDirName))
	free := diskFreeBytes(rootAbs)
	peak := newContentBytes + backupBytes + stateBytes + LogHeadroom
	enough := true
	if free >= 0 {
		enough = free >= peak
	}
	p.Disk = DiskEstimate{
		NewContentBytes: newContentBytes,
		BackupBytes:     backupBytes,
		StateBytes:      stateBytes,
		LogHeadroom:     LogHeadroom,
		PeakBytes:       peak,
		FreeBytes:       free,
		Enough:          enough,
	}
	return p, nil
}

func labelFor(category, rel string) string {
	switch category {
	case CatNew:
		return "新建文件 " + rel
	case CatConfig:
		return "生成配置 " + rel
	case CatOverwrite:
		return "覆盖旧文件 " + rel
	default:
		return "写入 " + rel
	}
}

// InlineStepSpec is the protocol/check-friendly step description.
type InlineStepSpec struct {
	ID           string            `json:"id"`
	Kind         string            `json:"kind"`
	Category     string            `json:"category,omitempty"`
	Label        string            `json:"label,omitempty"`
	Rel          string            `json:"rel,omitempty"`
	Path         string            `json:"path,omitempty"` // alias for Rel
	Content      string            `json:"content,omitempty"`
	ContentB64   string            `json:"contentB64,omitempty"`
	Mode         uint32            `json:"mode,omitempty"`
	BackupStepID string            `json:"backupStepId,omitempty"`
	FaultMessage string            `json:"faultMessage,omitempty"`
	GateName     string            `json:"gateName,omitempty"`
	Values       map[string]string `json:"values,omitempty"`
}

// NormalizeInlinePlan converts protocol step specs into ordered Steps and
// derives categories from the current target state.
func NormalizeInlinePlan(root string, specs []InlineStepSpec) ([]*Step, error) {
	rootAbs, err := filepath.Abs(root)
	if err != nil {
		return nil, err
	}
	steps := make([]*Step, 0, len(specs))
	for i, sp := range specs {
		rel := sp.Rel
		if rel == "" {
			rel = sp.Path
		}
		rel = filepath.ToSlash(filepath.Clean(rel))
		kind := sp.Kind
		if kind == "" {
			switch {
			case sp.Content != "" || sp.ContentB64 != "":
				kind = KindWrite
			case sp.FaultMessage != "":
				kind = KindFault
			case sp.GateName != "":
				kind = KindGate
			default:
				kind = KindMkdir
			}
		}
		s := &Step{
			ID: sp.ID, Seq: i + 1, Kind: kind, Category: sp.Category, Label: sp.Label,
			Rel: rel, ContentText: sp.Content, ContentB64: sp.ContentB64, Mode: sp.Mode,
			BackupStepID: sp.BackupStepID, FaultMessage: sp.FaultMessage, GateName: sp.GateName,
			Values: sp.Values, Status: StepPending,
		}
		if s.ID == "" {
			s.ID = fmt.Sprintf("%s:%s", kind, rel)
			if s.ID == kind+":" {
				s.ID = fmt.Sprintf("%s:%d", kind, i+1)
			}
		}
		if s.Label == "" {
			s.Label = defaultStepLabel(s)
		}
		if s.Kind == KindWrite {
			if s.ContentText != "" {
				s.PlannedBytes = int64(len([]byte(s.ContentText)))
			} else if s.ContentB64 != "" {
				if b, err := base64.StdEncoding.DecodeString(s.ContentB64); err == nil {
					s.PlannedBytes = int64(len(b))
				}
			}
		}
		// Planning facts + category derivation for path-bearing steps.
		if rel != "" && (kind == KindWrite || kind == KindBackup || kind == KindMkdir) {
			abs, err := SafeJoin(rootAbs, rel)
			if err != nil {
				return nil, err
			}
			if info, err := os.Lstat(abs); err == nil {
				s.ExistsBefore = true
				s.SizeBefore = info.Size()
				if info.Mode().IsRegular() {
					if h, err := SHA256File(abs); err == nil {
						s.HashBefore = h
					}
				}
			}
			if s.Category == "" && kind == KindWrite {
				if s.ExistsBefore {
					s.Category = CatOverwrite
				} else {
					s.Category = CatNew
				}
			}
			if s.Category == "" && kind == KindMkdir {
				s.Category = CatDir
			}
		}
		steps = append(steps, s)
	}
	return steps, nil
}

func defaultStepLabel(s *Step) string {
	switch s.Kind {
	case KindMkdir:
		return "创建目录 " + s.Rel
	case KindBackup:
		return "备份 " + s.Rel
	case KindWrite:
		if s.Category == CatConfig {
			return "生成配置 " + s.Rel
		}
		if s.Category == CatOverwrite {
			return "覆盖写入 " + s.Rel
		}
		return "新建写入 " + s.Rel
	case KindFault:
		return "可控故障点"
	case KindGate:
		return "等待放行：" + s.GateName
	}
	return s.ID
}

// PlanDigest returns a stable hex digest of the executable steps, used to
// detect that a resumed journal matches the plan that was started.
func PlanDigest(steps []*Step) string {
	h := sha256.New()
	for _, s := range steps {
		fmt.Fprintf(h, "%d|%s|%s|%s|%s|%s|%s\n", s.Seq, s.ID, s.Kind, s.Rel, s.SourceRel, s.ContentText, s.ContentB64)
	}
	return hex.EncodeToString(h.Sum(nil))
}
