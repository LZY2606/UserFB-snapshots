// Package hexedit implements the authoritative binary working-copy engine for
// the firmware training page.
//
// The browser never owns the saved bytes: every committed edit is applied here
// to the Go-held working copy and atomically persisted to work.bin. The engine
// keeps an inverse operation stack so a complete byte input (two hex nibbles in
// the UI) is exactly one undo step, and every operation records the selection
// that was active before it so undo can restore it.
package hexedit

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"sync"
	"time"
)

// MaxFileSize is the largest working copy the trainer accepts: 16 MiB.
const MaxFileSize = 16 << 20

// RowWidth is the fixed number of bytes rendered per virtualized row.
const RowWidth = 16

// MaxRowsPerRequest bounds the paged row API.
const MaxRowsPerRequest = 256

var idPattern = regexp.MustCompile(`^[0-9a-f]{16,64}$`)

// ErrNotFound is returned when a session id does not exist.
var ErrNotFound = errors.New("session not found")

// Selection is a half-open byte range [Start, End). A collapsed selection has
// Start == End and denotes the caret position.
type Selection struct {
	Start int `json:"start"`
	End   int `json:"end"`
}

// Op kinds.
const (
	OpByte   = "byte"   // one complete byte commit (two nibbles or one ASCII char)
	OpDelete = "delete" // removal of a byte range
)

// Op is one undoable, already-committed editing step.
type Op struct {
	ID        int       `json:"id"`
	Kind      string    `json:"kind"`
	Mode      string    `json:"mode,omitempty"` // "overwrite" | "insert" (byte ops)
	Offset    int       `json:"offset"`
	OldByte   *byte     `json:"oldByte,omitempty"` // replaced byte (overwrite in place)
	NewByte   *byte     `json:"newByte,omitempty"` // committed byte (insert / overwrite)
	Appended  bool      `json:"appended,omitempty"`
	Removed   []byte    `json:"removed,omitempty"` // bytes removed by a delete
	SelBefore Selection `json:"selBefore"`
	SelAfter  Selection `json:"selAfter"`
	Label     string    `json:"label,omitempty"`
}

// Row is one virtualized display row. Bytes has length 0..RowWidth; the last
// row of a file may be shorter (an incomplete final row).
type Row struct {
	Index  int    `json:"index"`
	Offset int    `json:"offset"`
	Bytes  []byte `json:"bytes"`
}

// Meta is the per-session metadata file written next to the working copy.
type Meta struct {
	ID        string    `json:"id"`
	Name      string    `json:"name"`
	Size      int       `json:"size"`
	CreatedAt time.Time `json:"createdAt"`
}

// Engine is a single open working copy with its undo stack. All methods are
// safe for concurrent use by the HTTP handlers.
type Engine struct {
	mu       sync.Mutex
	id       string
	dir      string
	name     string
	data     []byte
	original []byte
	undo     []*Op
	nextID   int
	created  time.Time
}

// Store owns all live sessions and the data directory on disk.
type Store struct {
	mu       sync.Mutex
	dataDir  string
	sessions map[string]*Engine
}

// NewStore creates (or opens) the store rooted at dataDir.
func NewStore(dataDir string) (*Store, error) {
	if dataDir == "" {
		dataDir = filepath.Join(".", ".hexedit-data")
	}
	abs, err := filepath.Abs(dataDir)
	if err != nil {
		return nil, err
	}
	if err := os.MkdirAll(filepath.Join(abs, "sessions"), 0o755); err != nil {
		return nil, fmt.Errorf("create data dir: %w", err)
	}
	return &Store{dataDir: abs, sessions: make(map[string]*Engine)}, nil
}

// DataDir returns the absolute root directory (exposed by /api/health so the
// training checks can inspect the Go-saved working copies).
func (s *Store) DataDir() string { return s.dataDir }

// CreateFromBytes materializes a new session: the user-selected copy is saved
// as original.bin and the editable working copy as work.bin.
func (s *Store) CreateFromBytes(name string, data []byte) (*Engine, error) {
	if len(data) > MaxFileSize {
		return nil, fmt.Errorf("file too large: %d bytes exceeds %d", len(data), MaxFileSize)
	}
	if name == "" {
		name = "firmware.bin"
	}
	name = filepath.Base(name)
	if name == "." || name == string(filepath.Separator) || name == "" {
		name = "firmware.bin"
	}

	id, err := newID()
	if err != nil {
		return nil, err
	}
	dir := filepath.Join(s.dataDir, "sessions", id)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, fmt.Errorf("create session dir: %w", err)
	}

	eng := &Engine{
		id:       id,
		dir:      dir,
		name:     name,
		data:     append([]byte(nil), data...),
		original: append([]byte(nil), data...),
		created:  time.Now().UTC(),
	}
	if err := eng.persistLocked(); err != nil {
		_ = os.RemoveAll(dir)
		return nil, err
	}
	if err := writeJSONAtomic(filepath.Join(dir, "meta.json"), Meta{
		ID: id, Name: name, Size: len(data), CreatedAt: eng.created,
	}); err != nil {
		_ = os.RemoveAll(dir)
		return nil, err
	}

	s.mu.Lock()
	s.sessions[id] = eng
	s.mu.Unlock()
	return eng, nil
}

// Get returns a live session by id.
func (s *Store) Get(id string) (*Engine, error) {
	if !idPattern.MatchString(id) {
		return nil, ErrNotFound
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	eng, ok := s.sessions[id]
	if !ok {
		return nil, ErrNotFound
	}
	return eng, nil
}

// Close removes the session and its on-disk working copy.
func (s *Store) Close(id string) error {
	if !idPattern.MatchString(id) {
		return ErrNotFound
	}
	s.mu.Lock()
	eng, ok := s.sessions[id]
	if ok {
		delete(s.sessions, id)
	}
	s.mu.Unlock()
	if !ok {
		return ErrNotFound
	}
	return os.RemoveAll(eng.dir)
}

func newID() (string, error) {
	var b [16]byte
	if _, err := rand.Read(b[:]); err != nil {
		return "", err
	}
	return hex.EncodeToString(b[:]), nil
}

// ID / Name / Size accessors.
func (e *Engine) ID() string   { return e.id }
func (e *Engine) Name() string { e.mu.Lock(); defer e.mu.Unlock(); return e.name }
func (e *Engine) Size() int    { e.mu.Lock(); defer e.mu.Unlock(); return len(e.data) }

// Meta returns a snapshot of session metadata.
func (e *Engine) Meta() Meta {
	e.mu.Lock()
	defer e.mu.Unlock()
	return Meta{ID: e.id, Name: e.name, Size: len(e.data), CreatedAt: e.created}
}

// WorkBytes returns a copy of the current saved working bytes.
func (e *Engine) WorkBytes() []byte {
	e.mu.Lock()
	defer e.mu.Unlock()
	return append([]byte(nil), e.data...)
}

// UndoDepth returns the number of undoable operations.
func (e *Engine) UndoDepth() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return len(e.undo)
}

// Rows returns the virtualized row window [start, start+count), clamped to the
// file's row count. Missing rows beyond EOF are not returned.
func (e *Engine) Rows(start, count int) ([]Row, int) {
	e.mu.Lock()
	defer e.mu.Unlock()

	totalRows := (len(e.data) + RowWidth - 1) / RowWidth
	if start < 0 {
		start = 0
	}
	if start > totalRows {
		start = totalRows
	}
	if count <= 0 {
		count = 32
	}
	if count > MaxRowsPerRequest {
		count = MaxRowsPerRequest
	}
	end := start + count
	if end > totalRows {
		end = totalRows
	}
	rows := make([]Row, 0, end-start)
	for i := start; i < end; i++ {
		off := i * RowWidth
		n := RowWidth
		if off+n > len(e.data) {
			n = len(e.data) - off
		}
		chunk := append([]byte(nil), e.data[off:off+n]...)
		rows = append(rows, Row{Index: i, Offset: off, Bytes: chunk})
	}
	return rows, totalRows
}

// CommitByte applies one complete byte input.
//
// mode "overwrite" replaces the byte at offset; when offset == len(data) the
// complete byte is appended (the EOF-overwrite rule). mode "insert" inserts
// the byte at offset (offset may equal len(data)). selBefore is the selection
// active in the browser at commit time and is stored for undo restoration.
func (e *Engine) CommitByte(offset int, value byte, mode string, selBefore Selection) (*Op, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	if mode != "overwrite" && mode != "insert" {
		return nil, fmt.Errorf("invalid mode %q", mode)
	}
	if offset < 0 || offset > len(e.data) {
		return nil, fmt.Errorf("offset %d out of range [0,%d]", offset, len(e.data))
	}

	e.nextID++
	op := &Op{
		ID:        e.nextID,
		Kind:      OpByte,
		Mode:      mode,
		Offset:    offset,
		SelBefore: normalizeSelection(selBefore, len(e.data)),
		SelAfter:  Selection{Start: offset + 1, End: offset + 1},
		Label:     fmt.Sprintf("commit byte %02X @%d (%s)", value, offset, mode),
	}

	switch mode {
	case "overwrite":
		if offset < len(e.data) {
			old := e.data[offset]
			op.OldByte = &old
			v := value
			op.NewByte = &v
			e.data[offset] = value
		} else {
			// Overwrite at EOF with a complete byte is an append.
			v := value
			op.NewByte = &v
			op.Appended = true
			e.data = append(e.data, value)
		}
	case "insert":
		v := value
		op.NewByte = &v
		e.data = insertByte(e.data, offset, value)
	}

	if err := e.persistLocked(); err != nil {
		// Roll the in-memory change back so memory matches the disk.
		e.inverseLocked(op)
		return nil, err
	}
	e.undo = append(e.undo, op)
	return op, nil
}

// DeleteRange removes bytes [start,end). The post-operation selection collapses
// to the deletion start. selBefore is the selection the user had (typically the
// deleted range) and is restored by undo.
func (e *Engine) DeleteRange(start, end int, selBefore Selection) (*Op, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	if start < 0 || end < start || end > len(e.data) {
		return nil, fmt.Errorf("invalid delete range [%d,%d) for size %d", start, end, len(e.data))
	}
	if start == end {
		return nil, errors.New("empty selection: nothing to delete")
	}

	e.nextID++
	removed := append([]byte(nil), e.data[start:end]...)
	op := &Op{
		ID:        e.nextID,
		Kind:      OpDelete,
		Offset:    start,
		Removed:   removed,
		SelBefore: normalizeSelection(selBefore, len(e.data)),
		SelAfter:  Selection{Start: start, End: start},
		Label:     fmt.Sprintf("delete [%d,%d) (%d bytes)", start, end, end-start),
	}

	e.data = append(append([]byte(nil), e.data[:start]...), e.data[end:]...)
	if err := e.persistLocked(); err != nil {
		e.inverseLocked(op)
		return nil, err
	}
	e.undo = append(e.undo, op)
	return op, nil
}

// Undo reverses the latest operation and returns it. The caller restores the
// browser selection from op.SelBefore. If the stack is empty it returns
// (nil, nil).
func (e *Engine) Undo() (*Op, int, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	if len(e.undo) == 0 {
		return nil, len(e.data), nil
	}
	op := e.undo[len(e.undo)-1]
	e.undo = e.undo[:len(e.undo)-1]
	e.inverseLocked(op)
	if err := e.persistLocked(); err != nil {
		// Best effort: re-apply the forward op to keep memory consistent with
		// the failed rollback path, then report.
		e.applyLocked(op)
		e.undo = append(e.undo, op)
		return nil, len(e.data), err
	}
	return op, len(e.data), nil
}

// inverseLocked reverses op on e.data. Caller holds e.mu.
func (e *Engine) inverseLocked(op *Op) {
	switch op.Kind {
	case OpByte:
		switch op.Mode {
		case "overwrite":
			if op.Appended {
				// Forward appended op.NewByte at op.Offset (== old length).
				e.data = append(e.data[:op.Offset], e.data[op.Offset+1:]...)
			} else if op.OldByte != nil {
				e.data[op.Offset] = *op.OldByte
			}
		case "insert":
			e.data = append(e.data[:op.Offset], e.data[op.Offset+1:]...)
		}
	case OpDelete:
		e.data = insertBytes(e.data, op.Offset, op.Removed)
	}
}

// applyLocked re-applies an op (used only when undo persistence fails).
func (e *Engine) applyLocked(op *Op) {
	switch op.Kind {
	case OpByte:
		switch op.Mode {
		case "overwrite":
			if op.Appended && op.NewByte != nil {
				e.data = append(e.data, *op.NewByte)
			} else if op.NewByte != nil {
				e.data[op.Offset] = *op.NewByte
			}
		case "insert":
			if op.NewByte != nil {
				e.data = insertByte(e.data, op.Offset, *op.NewByte)
			}
		}
	case OpDelete:
		e.data = append(append([]byte(nil), e.data[:op.Offset]...), e.data[op.Offset+len(op.Removed):]...)
	}
}

// persistLocked atomically replaces work.bin with the current bytes.
// Caller holds e.mu.
func (e *Engine) persistLocked() error {
	path := filepath.Join(e.dir, "work.bin")
	tmp, err := os.CreateTemp(e.dir, ".work-*.tmp")
	if err != nil {
		return fmt.Errorf("create temp work copy: %w", err)
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName) // no-op after successful rename
	if _, err := tmp.Write(e.data); err != nil {
		tmp.Close()
		return fmt.Errorf("write work copy: %w", err)
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		return fmt.Errorf("sync work copy: %w", err)
	}
	if err := tmp.Close(); err != nil {
		return fmt.Errorf("close work copy: %w", err)
	}
	if err := os.Rename(tmpName, path); err != nil {
		return fmt.Errorf("replace work copy: %w", err)
	}
	return nil
}

func insertByte(data []byte, offset int, b byte) []byte {
	out := make([]byte, 0, len(data)+1)
	out = append(out, data[:offset]...)
	out = append(out, b)
	out = append(out, data[offset:]...)
	return out
}

func insertBytes(data []byte, offset int, chunk []byte) []byte {
	out := make([]byte, 0, len(data)+len(chunk))
	out = append(out, data[:offset]...)
	out = append(out, chunk...)
	out = append(out, data[offset:]...)
	return out
}

func normalizeSelection(s Selection, size int) Selection {
	if s.Start < 0 {
		s.Start = 0
	}
	if s.End < s.Start {
		s.End = s.Start
	}
	if s.Start > size {
		s.Start = size
	}
	if s.End > size {
		s.End = size
	}
	return s
}

func writeJSONAtomic(path string, v any) error {
	b, err := json.MarshalIndent(v, "", "  ")
	if err != nil {
		return err
	}
	tmp := path + ".tmp"
	if err := os.WriteFile(tmp, b, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}
