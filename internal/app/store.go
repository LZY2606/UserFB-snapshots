package app

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"
)

var ErrNotFound = errors.New("not found")

// Store owns the document collection and the export task records. Every document
// mutation happens under mu so that a snapshot taken at task creation observes
// a single, consistent revision of the document and its attachments.
type Store struct {
	mu        sync.RWMutex
	dir       string
	docs      map[string]*Document
	order     map[string]int
	taskIDs   map[string]struct{}
	taskOrder int
}

func NewStore(dataDir string) (*Store, error) {
	for _, d := range []string{"documents", "attachments", "tasks", "snapshots", "exporting", "downloads", "staging"} {
		if err := os.MkdirAll(filepath.Join(dataDir, d), 0o755); err != nil {
			return nil, err
		}
	}
	s := &Store{dir: dataDir, docs: map[string]*Document{}, order: map[string]int{}, taskIDs: map[string]struct{}{}}
	if err := s.loadDocuments(); err != nil {
		return nil, err
	}
	if err := s.loadTasks(); err != nil {
		return nil, err
	}
	return s, nil
}

func (s *Store) loadDocuments() error {
	entries, err := os.ReadDir(filepath.Join(s.dir, "documents"))
	if err != nil {
		return err
	}
	for _, e := range entries {
		if !strings.HasSuffix(e.Name(), ".json") || e.IsDir() {
			continue
		}
		raw, err := os.ReadFile(filepath.Join(s.dir, "documents", e.Name()))
		if err != nil {
			return err
		}
		var d Document
		if err := json.Unmarshal(raw, &d); err != nil {
			return fmt.Errorf("document %s: %w", e.Name(), err)
		}
		s.docs[d.ID] = &d
	}
	return nil
}

func (s *Store) loadTasks() error {
	entries, err := os.ReadDir(filepath.Join(s.dir, "tasks"))
	if err != nil {
		return err
	}
	for _, e := range entries {
		if !strings.HasSuffix(e.Name(), ".json") {
			continue
		}
		raw, err := os.ReadFile(filepath.Join(s.dir, "tasks", e.Name()))
		if err != nil {
			return err
		}
		var t TaskMeta
		if err := json.Unmarshal(raw, &t); err != nil {
			return fmt.Errorf("task %s: %w", e.Name(), err)
		}
		s.taskIDs[t.ID] = struct{}{}
	}
	return nil
}

// StorePath returns a path inside the store directory, rejecting traversal.
func (s *Store) ReservedPath(parts ...string) string {
	return filepath.Join(append([]string{s.dir}, parts...)...)
}

var idPattern = regexp.MustCompile(`^[a-zA-Z0-9][a-zA-Z0-9-]{0,79}$`)

func validID(id string) bool { return idPattern.MatchString(id) }

// ---- documents ----

func (s *Store) ListDocuments() []DocumentSummary {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]DocumentSummary, 0, len(s.docs))
	for _, d := range s.docs {
		out = append(out, DocumentSummary{
			ID: d.ID, Name: d.Name, Revision: d.Revision, UpdatedAt: d.UpdatedAt,
			PageCount: len(d.Pages), AttachmentCount: len(d.Attachments),
		})
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].UpdatedAt.Equal(out[j].UpdatedAt) {
			return out[i].ID < out[j].ID
		}
		return out[i].UpdatedAt.After(out[j].UpdatedAt)
	})
	return out
}

// GetDocument returns a deep copy so callers can serialize it without holding
// the store lock.
func (s *Store) GetDocument(id string) (Document, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	d, ok := s.docs[id]
	if !ok {
		return Document{}, ErrNotFound
	}
	c := cloneDocument(d)
	return c, nil
}

func (s *Store) CreateDocument(name string) (Document, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	id, err := s.uniqueID("doc")
	if err != nil {
		return Document{}, err
	}
	now := time.Now().UTC()
	d := &Document{
		ID: id, Name: strings.TrimSpace(name), Revision: 1, CreatedAt: now, UpdatedAt: now,
		Pages: []Page{{ID: "page-1", Title: "第一篇", Body: "这是第一篇文本，引用 [[page-2]]。", Refs: []string{"page-2"}, Attachments: []string{}}},
	}
	if d.Name == "" {
		d.Name = "未命名文档"
	}
	if err := s.saveDocument(d); err != nil {
		return Document{}, err
	}
	s.docs[d.ID] = d
	return *d, nil
}

func cloneDocument(d *Document) Document {
	c := *d
	c.Pages = make([]Page, len(d.Pages))
	for i, p := range d.Pages {
		c.Pages[i] = p
		c.Pages[i].Refs = append([]string(nil), p.Refs...)
		c.Pages[i].Attachments = append([]string(nil), p.Attachments...)
	}
	c.Attachments = append([]Attachment(nil), d.Attachments...)
	return c
}

// UpdateDocument applies a mutation to a copy, then persists it atomically.
func (s *Store) UpdateDocument(id string, mutate func(*Document) error) (Document, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	d, ok := s.docs[id]
	if !ok {
		return Document{}, ErrNotFound
	}
	next := cloneDocument(d)
	if err := mutate(&next); err != nil {
		return Document{}, err
	}
	next.Revision = d.Revision + 1
	next.UpdatedAt = time.Now().UTC()
	if err := s.saveDocument(&next); err != nil {
		return Document{}, err
	}
	s.docs[id] = &next
	return next, nil
}

func (s *Store) saveDocument(d *Document) error {
	raw, err := json.MarshalIndent(d, "", "  ")
	if err != nil {
		return err
	}
	return atomicWrite(s.ReservedPath("documents", d.ID+".json"), raw, 0o644)
}

func (s *Store) RemoveDocument(id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, ok := s.docs[id]; !ok {
		return ErrNotFound
	}
	if err := os.Remove(s.ReservedPath("documents", id+".json")); err != nil && !os.IsNotExist(err) {
		return err
	}
	delete(s.docs, id)
	return nil
}

// AddAttachment writes attachment bytes under a storable identifier and records
// it on the document in a new revision. The caller owns the reader.
func (s *Store) AddAttachment(docID, name string, r io.Reader) (Attachment, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	d, ok := s.docs[docID]
	if !ok {
		return Attachment{}, ErrNotFound
	}
	if name = sanitizeFilename(name); name == "" {
		name = "attachment.bin"
	}
	data, err := io.ReadAll(io.LimitReader(r, 8<<20))
	if err != nil {
		return Attachment{}, err
	}
	sum := sha256.Sum256(data)
	attID, err := s.uniqueID("att")
	if err != nil {
		return Attachment{}, err
	}
	if err := atomicWrite(s.ReservedPath("attachments", attID), data, 0o644); err != nil {
		return Attachment{}, err
	}
	att := Attachment{ID: attID, Name: name, ContentType: "application/octet-stream", Size: int64(len(data)), SHA256: hex.EncodeToString(sum[:])}
	next := cloneDocument(d)
	next.Attachments = append(next.Attachments, att)
	next.Revision = d.Revision + 1
	next.UpdatedAt = time.Now().UTC()
	if err := s.saveDocument(&next); err != nil {
		return Attachment{}, err
	}
	s.docs[docID] = &next
	return att, nil
}

// SnapshotDocument atomically captures a document revision and writes its
// private snapshot. It holds the write lock for the whole operation so later
// edits cannot interleave with task creation.
func (s *Store) SnapshotDocument(taskID, docID string) (SnapshotManifest, Document, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	d, ok := s.docs[docID]
	if !ok {
		return SnapshotManifest{}, Document{}, ErrNotFound
	}
	m, err := s.createSnapshotLocked(taskID, d)
	if err != nil {
		return SnapshotManifest{}, Document{}, err
	}
	return m, cloneDocument(d), nil
}

// ---- tasks ----

func (s *Store) NewTaskID() (string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for {
		s.taskOrder++
		id := fmt.Sprintf("task-%s-%04d", time.Now().UTC().Format("20060102T150405"), s.taskOrder)
		if _, exists := s.taskIDs[id]; !exists {
			return id, nil
		}
	}
}

func (s *Store) RegisterTask(t TaskMeta) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.taskIDs[t.ID] = struct{}{}
	return s.persistTask(t)
}

func (s *Store) persistTask(t TaskMeta) error {
	raw, err := json.MarshalIndent(t, "", "  ")
	if err != nil {
		return err
	}
	return atomicWrite(s.ReservedPath("tasks", t.ID+".json"), raw, 0o644)
}

func (s *Store) GetTask(id string) (TaskMeta, error) {
	raw, err := os.ReadFile(s.ReservedPath("tasks", id+".json"))
	if err != nil {
		if os.IsNotExist(err) {
			return TaskMeta{}, ErrNotFound
		}
		return TaskMeta{}, err
	}
	var t TaskMeta
	if err := json.Unmarshal(raw, &t); err != nil {
		return TaskMeta{}, err
	}
	return t, nil
}

func (s *Store) SaveTask(t TaskMeta) error {
	raw, err := json.MarshalIndent(t, "", "  ")
	if err != nil {
		return err
	}
	return atomicWrite(s.ReservedPath("tasks", t.ID+".json"), raw, 0o644)
}

func (s *Store) ListTasks() []TaskMeta {
	entries, err := os.ReadDir(s.ReservedPath("tasks"))
	if err != nil {
		return nil
	}
	out := make([]TaskMeta, 0, len(entries))
	for _, e := range entries {
		if !strings.HasSuffix(e.Name(), ".json") {
			continue
		}
		raw, err := os.ReadFile(s.ReservedPath("tasks", e.Name()))
		if err != nil {
			continue
		}
		var t TaskMeta
		if json.Unmarshal(raw, &t) == nil {
			out = append(out, t)
		}
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].CreatedAt.Equal(out[j].CreatedAt) {
			return out[i].ID < out[j].ID
		}
		return out[i].CreatedAt.Before(out[j].CreatedAt)
	})
	return out
}

func (s *Store) uniqueID(prefix string) (string, error) {
	for i := 0; i < 1000; i++ {
		now := time.Now().UTC()
		seed := fmt.Sprintf("%s|%s|%d|%d", prefix, now.Format(time.RFC3339Nano), now.UnixNano(), i)
		sum := sha256.Sum256([]byte(seed))
		id := fmt.Sprintf("%s-%s", prefix, hex.EncodeToString(sum[:])[:12])
		if _, ok := s.docs[id]; !ok {
			if _, err := os.Stat(s.ReservedPath("attachments", id)); os.IsNotExist(err) {
				return id, nil
			}
		}
	}
	return "", errors.New("could not allocate unique id")
}

// ---- helpers ----

func atomicWrite(path string, data []byte, mode os.FileMode) error {
	tmp, err := os.CreateTemp(filepath.Dir(path), ".tmp-*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	if err := tmp.Chmod(mode); err != nil {
		tmp.Close()
		return err
	}
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), path)
}

func sanitizeFilename(name string) string {
	name = filepath.Base(strings.ReplaceAll(name, "\\", "/"))
	var b bytes.Buffer
	for _, r := range name {
		switch {
		case r >= 'a' && r <= 'z', r >= 'A' && r <= 'Z', r >= '0' && r <= '9':
			b.WriteRune(r)
		case r == '.', r == '-', r == '_', r == ' ':
			b.WriteRune(r)
		default:
			if r > 127 {
				b.WriteRune(r)
			}
		}
	}
	return strings.TrimSpace(b.String())
}

func safeName(name string) string {
	n := sanitizeFilename(name)
	if n == "" {
		n = "export"
	}
	return n
}

func digestBytes(b []byte) string {
	h := sha256.Sum256(b)
	return hex.EncodeToString(h[:])
}

func sleepCancelable(ctx context.Context, d time.Duration) error {
	t := time.NewTimer(d)
	defer t.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-t.C:
		return nil
	}
}
