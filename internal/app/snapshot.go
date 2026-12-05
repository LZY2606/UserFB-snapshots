package app

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"
)

// CreateSnapshot captures the document exactly as it existed when the task was
// submitted. The caller holds store.mu, so no edit can interleave with this
// capture. All bytes are copied into data/snapshots/<taskID>, which belongs to
// this task alone; the live document may be renamed, edited or deleted freely
// afterwards without changing this task's payload.
func (s *Store) createSnapshotLocked(taskID string, d *Document) (SnapshotManifest, error) {
	root := s.ReservedPath("snapshots", taskID)
	if err := os.MkdirAll(filepath.Join(root, "pages"), 0o755); err != nil {
		return SnapshotManifest{}, err
	}
	if err := os.MkdirAll(filepath.Join(root, "attachments"), 0o755); err != nil {
		return SnapshotManifest{}, err
	}
	m := SnapshotManifest{
		Format: "offline-export-snapshot", TaskID: taskID,
		DocumentID: d.ID, DocumentName: d.Name, DocumentRevision: d.Revision,
		CreatedAt: timeNow(),
	}
	pageFiles := pageZipNames(d.Pages)
	for i, p := range d.Pages {
		body := []byte(p.Body)
		pageFile := pageFiles[i]
		if err := atomicWrite(filepath.Join(root, "pages", pageFile), body, 0o644); err != nil {
			return SnapshotManifest{}, err
		}
		m.Pages = append(m.Pages, SnapshotPage{
			ID: p.ID, Title: p.Title, BodyPath: "pages/" + pageFile,
			BodySHA256: digestBytes(body), Refs: append([]string(nil), p.Refs...),
			Attachments: append([]string(nil), p.Attachments...),
		})
	}
	for _, a := range d.Attachments {
		data, err := os.ReadFile(s.ReservedPath("attachments", a.ID))
		if err != nil {
			return SnapshotManifest{}, fmt.Errorf("snapshot attachment %s: %w", a.ID, err)
		}
		dest := filepath.Join(root, "attachments", a.ID)
		if err := atomicWrite(dest, data, 0o644); err != nil {
			return SnapshotManifest{}, err
		}
		m.Attachments = append(m.Attachments, SnapshotAttachment{
			ID: a.ID, Name: a.Name, ContentType: a.ContentType, Size: int64(len(data)),
			SHA256: digestBytes(data), Path: "attachments/" + a.ID,
		})
	}
	raw, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		return SnapshotManifest{}, err
	}
	if err := atomicWrite(filepath.Join(root, "manifest.json"), raw, 0o644); err != nil {
		return SnapshotManifest{}, err
	}
	return m, nil
}

func timeNow() (t time.Time) { return time.Now().UTC() }

func readSnapshot(dataDir, taskID string) (SnapshotManifest, error) {
	var m SnapshotManifest
	raw, err := os.ReadFile(filepath.Join(dataDir, "snapshots", taskID, "manifest.json"))
	if err == nil {
		err = json.Unmarshal(raw, &m)
	}
	return m, err
}

// attachmentZipPath allocates a stable, human-readable path for an attachment
// inside the publication ZIP, disambiguating duplicate filenames.
func attachmentZipPaths(atts []SnapshotAttachment) map[string]string {
	out := make(map[string]string, len(atts))
	used := map[string]bool{}
	for _, a := range atts {
		name := sanitizeFilename(a.Name)
		if name == "" {
			name = "attachment"
		}
		base, ext := name, ""
		if i := strings.LastIndex(name, "."); i > 0 {
			base, ext = name[:i], name[i:]
		}
		candidate := name
		if used[strings.ToLower(candidate)] {
			suffix := a.ID
			if len(suffix) > 6 {
				suffix = suffix[len(suffix)-6:]
			}
			candidate = base + "-" + suffix + ext
		}
		for used[strings.ToLower(candidate)] {
			candidate = base + "-" + a.ID + ext
			break
		}
		used[strings.ToLower(candidate)] = true
		out[a.ID] = "attachments/" + candidate
	}
	return out
}

// pageZipNames derives unique, path-safe archive filenames for page bodies.
// Page ids are normally generated, but sanitising here keeps a hand-edited
// document from creating traversal or duplicate entries.
func pageZipNames(pages []Page) []string {
	out := make([]string, len(pages))
	used := map[string]bool{}
	for i, p := range pages {
		base := sanitizeFilename(p.ID)
		if base == "" {
			base = fmt.Sprintf("page-%d", i+1)
		}
		base = strings.TrimSuffix(base, ".txt")
		if base == "" || base == "." {
			base = fmt.Sprintf("page-%d", i+1)
		}
		name := base + ".txt"
		if used[strings.ToLower(name)] {
			name = fmt.Sprintf("%s-%d.txt", base, i+1)
		}
		for used[strings.ToLower(name)] {
			name = fmt.Sprintf("%s-%d-%d.txt", base, i+1, len(used))
		}
		used[strings.ToLower(name)] = true
		out[i] = name
	}
	return out
}
