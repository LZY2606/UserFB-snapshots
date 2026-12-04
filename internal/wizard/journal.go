package wizard

import (
	"bufio"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"
)

// BackupMeta is the sidecar recorded next to a backup byte copy.
type BackupMeta struct {
	Rel      string    `json:"rel"`
	Mode     uint32    `json:"mode"`
	Size     int64     `json:"size"`
	SHA256   string    `json:"sha256"`
	ModTime  time.Time `json:"modTime"`
	BackedAt time.Time `json:"backedAt"`
	StepID   string    `json:"stepId"`
}

// Store owns the recoverable log and backup artifacts inside
// <root>/.wizard-state.
type Store struct {
	Root        string
	Dir         string
	BackupsDir  string
	JournalPath string
	EventsPath  string

	saveMu sync.Mutex
}

// OpenStore creates the state layout if needed.
func OpenStore(root string) (*Store, error) {
	rootAbs, err := filepath.Abs(root)
	if err != nil {
		return nil, err
	}
	dir := filepath.Join(rootAbs, StateDirName)
	bak := filepath.Join(dir, "backups")
	if err := os.MkdirAll(bak, 0o700); err != nil {
		return nil, fmt.Errorf("create state dir: %w", err)
	}
	return &Store{
		Root:        rootAbs,
		Dir:         dir,
		BackupsDir:  bak,
		JournalPath: filepath.Join(dir, "journal.json"),
		EventsPath:  filepath.Join(dir, "events.ndjson"),
	}, nil
}

// LoadJournal returns nil, nil when no journal exists yet.
func (s *Store) LoadJournal() (*Journal, error) {
	raw, err := os.ReadFile(s.JournalPath)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, nil
		}
		return nil, err
	}
	var j Journal
	if err := json.Unmarshal(raw, &j); err != nil {
		return nil, fmt.Errorf("parse journal %s: %w", s.JournalPath, err)
	}
	return &j, nil
}

// SaveJournal atomically persists the journal: write temp + fsync + rename.
// The rename is atomic on the same filesystem, so a crash never leaves a
// half-written journal.
func (s *Store) SaveJournal(j *Journal) error {
	s.saveMu.Lock()
	defer s.saveMu.Unlock()
	j.Version = JournalVersion
	j.UpdatedAt = time.Now()
	raw, err := json.MarshalIndent(j, "", "  ")
	if err != nil {
		return err
	}
	tmp := s.JournalPath + ".tmp"
	f, err := os.OpenFile(tmp, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o600)
	if err != nil {
		return err
	}
	if _, err := f.Write(raw); err != nil {
		f.Close()
		os.Remove(tmp)
		return err
	}
	if err := f.Sync(); err != nil {
		f.Close()
		os.Remove(tmp)
		return err
	}
	if err := f.Close(); err != nil {
		os.Remove(tmp)
		return err
	}
	if err := os.Rename(tmp, s.JournalPath); err != nil {
		return err
	}
	// Best-effort directory fsync so the rename is durable.
	if d, err := os.Open(s.Dir); err == nil {
		_ = d.Sync()
		_ = d.Close()
	}
	return nil
}

// AppendEvent appends one JSON event line to the append-only audit log.
func (s *Store) AppendEvent(ev Event) error {
	s.saveMu.Lock()
	defer s.saveMu.Unlock()
	raw, err := json.Marshal(ev)
	if err != nil {
		return err
	}
	f, err := os.OpenFile(s.EventsPath, os.O_WRONLY|os.O_CREATE|os.O_APPEND, 0o600)
	if err != nil {
		return err
	}
	defer f.Close()
	if _, err := f.Write(append(raw, '\n')); err != nil {
		return err
	}
	return f.Sync()
}

// ReadEvents returns the raw event log lines (used by diagnostics/demo).
func (s *Store) ReadEvents() ([]string, error) {
	f, err := os.Open(s.EventsPath)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, nil
		}
		return nil, err
	}
	defer f.Close()
	var lines []string
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 0, 64*1024), 4*1024*1024)
	for sc.Scan() {
		lines = append(lines, sc.Text())
	}
	return lines, sc.Err()
}

// BackupPaths returns the backup byte path and its meta sidecar for a step.
// The name is derived from sequence + sanitized id so repeated runs do not
// collide and the path is filesystem-safe.
func (s *Store) BackupPaths(step *Step) (bakPath, metaPath string) {
	safe := sanitizeID(step.ID)
	base := fmt.Sprintf("%03d-%s", step.Seq, safe)
	bakPath = filepath.Join(s.BackupsDir, base+".bak")
	metaPath = bakPath + ".meta.json"
	return
}

func sanitizeID(id string) string {
	var b strings.Builder
	for _, r := range id {
		switch {
		case r >= 'a' && r <= 'z', r >= 'A' && r <= 'Z', r >= '0' && r <= '9', r == '-', r == '_':
			b.WriteRune(r)
		default:
			b.WriteByte('_')
		}
	}
	out := b.String()
	if len(out) > 80 {
		out = out[:80]
	}
	return out
}

// WriteBackup snapshots the regular file at target into the store and writes
// its metadata sidecar. Returns the backup paths and the captured facts.
func (s *Store) WriteBackup(step *Step, targetRel, targetAbs string) (*BackupMeta, string, string, error) {
	info, err := os.Lstat(targetAbs)
	if err != nil {
		return nil, "", "", err
	}
	if !info.Mode().IsRegular() {
		return nil, "", "", fmt.Errorf("cannot backup non-regular file %s", targetRel)
	}
	sum, err := SHA256File(targetAbs)
	if err != nil {
		return nil, "", "", err
	}
	bakPath, metaPath := s.BackupPaths(step)
	if err := copyFileBytes(targetAbs, bakPath, 0o600); err != nil {
		return nil, "", "", err
	}
	meta := &BackupMeta{
		Rel: targetRel, Mode: uint32(info.Mode().Perm()), Size: info.Size(),
		SHA256: sum, ModTime: info.ModTime(), BackedAt: time.Now(), StepID: step.ID,
	}
	raw, err := json.MarshalIndent(meta, "", "  ")
	if err != nil {
		return nil, "", "", err
	}
	if err := os.WriteFile(metaPath, raw, 0o600); err != nil {
		return nil, "", "", err
	}
	return meta, bakPath, metaPath, nil
}

// ReadBackupMeta loads a backup sidecar.
func ReadBackupMeta(metaPath string) (*BackupMeta, error) {
	raw, err := os.ReadFile(metaPath)
	if err != nil {
		return nil, err
	}
	var m BackupMeta
	if err := json.Unmarshal(raw, &m); err != nil {
		return nil, err
	}
	return &m, nil
}

// RemoveState deletes the whole private state directory (used by explicit
// reset). The caller must guarantee no run is in progress.
func (s *Store) RemoveState() error {
	return os.RemoveAll(s.Dir)
}

// FormatBytes renders a byte count for the UI/logs.
func FormatBytes(n int64) string {
	if n < 1024 {
		return strconv.FormatInt(n, 10) + " B"
	}
	units := []string{"KB", "MB", "GB", "TB"}
	v := float64(n)
	i := -1
	for v >= 1024 && i < len(units)-1 {
		v /= 1024
		i++
	}
	return fmt.Sprintf("%.1f %s", v, units[i])
}
