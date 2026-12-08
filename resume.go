package litestream

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"
	"os"
	"path/filepath"

	"github.com/benbjohnson/litestream/internal"
	"github.com/cespare/xxhash/v2"
)

// pageHashManifest stores a checksum of every database page at the end of the
// local shadow WAL together with a fingerprint of the database file. It lets
// litestream prove, after another process has checkpointed the WAL, which
// pages changed while litestream was not running, so an externally restarted
// WAL can be bridged inside the same generation instead of forcing a full
// snapshot re-upload.
//
// The manifest lives only in the local metadata directory; it is never
// replicated and it is not part of the on-replica snapshot or WAL format. If
// it is missing, stale, or cannot be validated then litestream falls back to
// starting a new generation, which is always safe.
type pageHashManifest struct {
	generation string
	pageSize   int
	pageN      uint32 // number of pages represented
	hashes     []uint64

	// Fingerprint of the database file the last time it was known to be
	// consistent with the shadow WAL (generation start or a litestream-run
	// checkpoint). While litestream holds its read lock the database file
	// cannot change, so any difference at resume proves another process
	// checkpointed the WAL into the database file.
	dbSize int64
	dbHash uint64

	// Identity (Unix inode) of the WAL file as last observed by litestream.
	// A SQLite checkpoint rewrites the file in place and keeps its identity,
	// whereas deleting and recreating the WAL changes it. A changed identity
	// means shadowed frames may have been lost, so the generation cannot be
	// bridged. walIdentityOK is false when the platform cannot provide an
	// identity (e.g. Windows).
	walIdentity   uint64
	walIdentityOK bool
}

const (
	pageHashManifestName    = "pagehash"
	pageHashManifestVersion = uint32(4)
)

func pageHashPath(db *DB) string {
	return filepath.Join(db.metaPath, pageHashManifestName)
}

func hashPage(b []byte) uint64 {
	return xxhash.Sum64(b)
}

// dbFileFingerprint returns the size and whole-file xxhash of the database.
func dbFileFingerprint(db *DB) (size int64, hash uint64, err error) {
	f, err := os.Open(db.Path())
	if err != nil {
		return 0, 0, err
	}
	defer f.Close()
	fi, err := f.Stat()
	if err != nil {
		return 0, 0, err
	}
	d := xxhash.New()
	if _, err := io.Copy(d, f); err != nil {
		return 0, 0, err
	}
	return fi.Size(), d.Sum64(), nil
}

// buildPageHashManifest hashes every page of the current database file to
// establish a baseline for a new generation.
func buildPageHashManifest(db *DB, generation string) (*pageHashManifest, error) {
	f, err := os.Open(db.Path())
	if err != nil {
		return nil, err
	}
	defer f.Close()

	fi, err := f.Stat()
	if err != nil {
		return nil, err
	}
	if fi.Size()%int64(db.pageSize) != 0 {
		return nil, fmt.Errorf("database file size %d is not page aligned", fi.Size())
	}

	pageN := uint32(fi.Size() / int64(db.pageSize))
	m := &pageHashManifest{
		generation: generation,
		pageSize:   db.pageSize,
		pageN:      pageN,
		hashes:     make([]uint64, pageN),
		dbSize:     fi.Size(),
	}

	d := xxhash.New()
	buf := make([]byte, db.pageSize)
	for i := uint32(0); i < pageN; i++ {
		if _, err := io.ReadFull(f, buf); err != nil {
			return nil, err
		}
		m.hashes[i] = hashPage(buf)
		_, _ = d.Write(buf)
	}
	m.dbHash = d.Sum64()
	if wfi, err := os.Stat(db.WALPath()); err == nil {
		if id, ok := internal.FileIdentity(wfi); ok {
			m.walIdentity, m.walIdentityOK = id, true
		}
	}
	return m, nil
}

// refreshWALIdentity records the current identity of the WAL file. It is
// updated whenever a new shadow WAL segment begins (i.e. litestream itself
// observes or performs a WAL restart), so the stored identity always matches
// the inode backing the current shadow WAL lineage.
func (m *pageHashManifest) refreshWALIdentity(db *DB) {
	if m == nil {
		return
	}
	if wfi, err := os.Stat(db.WALPath()); err == nil {
		if id, ok := internal.FileIdentity(wfi); ok {
			m.walIdentity, m.walIdentityOK = id, true
		} else {
			m.walIdentity, m.walIdentityOK = 0, false
		}
	}
}

// refreshDBFingerprint recomputes the database file fingerprint after
// litestream itself performs a checkpoint that writes frames into the file.
func (m *pageHashManifest) refreshDBFingerprint(db *DB) error {
	if m == nil {
		return nil
	}
	size, hash, err := dbFileFingerprint(db)
	if err != nil {
		return err
	}
	m.dbSize, m.dbHash = size, hash
	return nil
}

// syncDBFingerprint refreshes the persisted database file fingerprint whenever
// a checkpoint has changed the database file on disk. It is a no-op while the
// database file is unchanged, which is the steady state between checkpoints.
func (db *DB) syncDBFingerprint() error {
	if db.pageHashes == nil {
		return nil
	}
	fi, err := os.Stat(db.Path())
	if err != nil {
		return err
	}
	if fi.ModTime().Equal(db.lastDBModTime) && fi.Size() == db.lastDBSize {
		return nil
	}
	// On platforms that provide a stable WAL file identity the inode gate in
	// resumeGeneration() is authoritative, so the expensive whole-database
	// content hash is unnecessary. Record only the size from the stat.
	if db.pageHashes.walIdentityOK {
		db.pageHashes.dbSize = fi.Size()
	} else if err := db.pageHashes.refreshDBFingerprint(db); err != nil {
		return err
	}
	db.pageHashesDirty = true
	db.lastDBModTime = fi.ModTime()
	db.lastDBSize = fi.Size()
	return nil
}

// apply folds a committed (or in-flight but checksum-valid) WAL frame into the
// manifest. commitDBSize is the frame header's database size, which is only
// non-zero on commit records.
func (m *pageHashManifest) apply(pageNo uint32, page []byte, commitDBSize uint32) {
	if m == nil || pageNo == 0 {
		return
	}
	for uint32(len(m.hashes)) < pageNo {
		m.hashes = append(m.hashes, 0)
	}
	m.hashes[pageNo-1] = hashPage(page)
	if commitDBSize != 0 && commitDBSize > m.pageN {
		m.pageN = commitDBSize
	}
	// A commit record can claim a database size larger than any frame seen so
	// far (e.g. pages allocated by the current transaction); keep the slice
	// long enough to address every page up to the database size.
	for uint32(len(m.hashes)) < m.pageN {
		m.hashes = append(m.hashes, 0)
	}
}

// persist atomically writes the manifest to the local metadata directory.
func (m *pageHashManifest) persist(db *DB) error {
	if m == nil {
		return nil
	}

	// Header: fixed prefix (20) + generation name + db size/hash (16) +
	// wal identity (8) + wal identity flag (8).
	headerLen := 20 + GenerationNameLen + 32
	body := make([]byte, headerLen+8*int(m.pageN))
	binary.BigEndian.PutUint32(body[0:], 0x4c53484d) // "LSHM"
	binary.BigEndian.PutUint32(body[4:], pageHashManifestVersion)
	binary.BigEndian.PutUint32(body[8:], uint32(m.pageSize))
	binary.BigEndian.PutUint32(body[12:], m.pageN)
	binary.BigEndian.PutUint32(body[16:], uint32(GenerationNameLen))
	copy(body[20:20+GenerationNameLen], m.generation)
	off := 20 + GenerationNameLen
	binary.BigEndian.PutUint64(body[off:], uint64(m.dbSize))
	binary.BigEndian.PutUint64(body[off+8:], m.dbHash)
	binary.BigEndian.PutUint64(body[off+16:], m.walIdentity)
	var identityFlag uint64
	if m.walIdentityOK {
		identityFlag = 1
	}
	binary.BigEndian.PutUint64(body[off+24:], identityFlag)
	off = headerLen
	for _, h := range m.hashes[:m.pageN] {
		binary.BigEndian.PutUint64(body[off:], h)
		off += 8
	}

	checksum := hashPage(body[:off])
	footer := make([]byte, 8)
	binary.BigEndian.PutUint64(footer, checksum)

	filename := pageHashPath(db)
	tmp := filename + ".tmp"
	f, err := internal.CreateFile(tmp, db.fileInfo)
	if err != nil {
		return err
	}
	if _, err := f.Write(body[:off]); err != nil {
		_ = f.Close()
		return err
	}
	if _, err := f.Write(footer); err != nil {
		_ = f.Close()
		return err
	}
	if err := f.Sync(); err != nil {
		_ = f.Close()
		return err
	}
	if err := f.Close(); err != nil {
		return err
	}
	return os.Rename(tmp, filename)
}

// loadPageHashManifest reads and validates the manifest. A missing or invalid
// manifest returns an error so the caller can fall back to a new generation.
func loadPageHashManifest(db *DB, generation string) (*pageHashManifest, error) {
	buf, err := os.ReadFile(pageHashPath(db))
	if err != nil {
		return nil, err
	}
	if len(buf) < 20+GenerationNameLen+32+8 {
		return nil, fmt.Errorf("short page hash manifest")
	}
	if binary.BigEndian.Uint32(buf[0:]) != 0x4c53484d {
		return nil, fmt.Errorf("invalid page hash manifest magic")
	}
	if binary.BigEndian.Uint32(buf[4:]) != pageHashManifestVersion {
		return nil, fmt.Errorf("unsupported page hash manifest version")
	}

	storedChecksum := binary.BigEndian.Uint64(buf[len(buf)-8:])
	if hashPage(buf[:len(buf)-8]) != storedChecksum {
		return nil, fmt.Errorf("page hash manifest checksum mismatch")
	}

	m := &pageHashManifest{
		pageSize: int(binary.BigEndian.Uint32(buf[8:])),
		pageN:    binary.BigEndian.Uint32(buf[12:]),
	}
	nameLen := binary.BigEndian.Uint32(buf[16:])
	if int(nameLen) != GenerationNameLen || len(buf) < 20+int(nameLen)+32+8 {
		return nil, fmt.Errorf("invalid page hash manifest header")
	}
	m.generation = string(buf[20 : 20+nameLen])
	if m.generation != generation {
		return nil, fmt.Errorf("page hash manifest generation %q does not match %q", m.generation, generation)
	}
	if m.pageSize != db.pageSize {
		return nil, fmt.Errorf("page hash manifest page size %d does not match %d", m.pageSize, db.pageSize)
	}
	off := 20 + nameLen
	m.dbSize = int64(binary.BigEndian.Uint64(buf[off:]))
	m.dbHash = binary.BigEndian.Uint64(buf[off+8:])
	m.walIdentity = binary.BigEndian.Uint64(buf[off+16:])
	m.walIdentityOK = binary.BigEndian.Uint64(buf[off+24:]) == 1

	off = 20 + nameLen + 32
	if uint32(len(buf)-int(off)-8) != m.pageN*8 {
		return nil, fmt.Errorf("page hash manifest length mismatch")
	}
	m.hashes = make([]uint64, m.pageN)
	for i := uint32(0); i < m.pageN; i++ {
		m.hashes[i] = binary.BigEndian.Uint64(buf[off:])
		off += 8
	}
	return m, nil
}

// startNewGeneration starts a fresh generation and resets info so that the
// rest of Sync() replicates into the new, empty shadow WAL.
func (db *DB) startNewGeneration(info *syncInfo, reason string) error {
	generation, err := db.createGeneration()
	if err != nil {
		return fmt.Errorf("create generation: %w", err)
	}
	db.Logger.Info("sync: new generation", "generation", generation, "reason", reason)

	info.generation = generation
	info.shadowWALPath = db.ShadowWALPath(generation, 0)
	info.shadowWALSize = WALHeaderSize
	info.restart = false
	info.reason = ""
	return nil
}

// walFrame is a single committed WAL frame: a database page and its page number.
type walFrame struct {
	pageNo uint32
	page   []byte
}

// resumeGeneration attempts to bridge a primary WAL that was restarted by
// another process (typically an application checkpoint while litestream was
// shut down) without starting a new generation.
//
// The local page hash manifest proves exactly which pages differ between the
// shadow WAL end and the current database. The restart is then bridged inside
// the same generation:
//
//   - a new shadow WAL segment (next index) is synthesized with the current
//     WAL header and one committed frame per changed page;
//   - another segment (next index + 1) mirrors the committed prefix of the
//     current primary WAL.
//
// It returns false (and leaves the generation untouched) whenever continuity
// cannot be proven, in which case the caller starts a new generation and
// re-uploads a full snapshot.
func (db *DB) resumeGeneration(info *syncInfo) (bool, error) {
	generation := info.generation
	pageSize := db.pageSize

	manifest, err := loadPageHashManifest(db, generation)
	if err != nil {
		db.Logger.Warn("resume: no usable page hash manifest, falling back to new generation", "error", err)
		return false, nil
	}

	// Read the current primary WAL header. It carries the salts and byte
	// order of the WAL restarted by the other process.
	liveHdr, err := readWALHeader(db.WALPath())
	if err != nil {
		return false, fmt.Errorf("read live wal header: %w", err)
	}
	bo, err := headerByteOrder(liveHdr)
	if err != nil {
		return false, err
	}

	// Parse the committed frames of the current primary WAL.
	liveFrames, liveDBPageN, liveCommitSize, err := readCommittedWALFrames(db.WALPath(), pageSize, liveHdr)
	if err != nil {
		db.Logger.Warn("resume: cannot read live wal, falling back to new generation", "error", err)
		return false, nil
	}

	// Diff the current database file against the shadow WAL end, page by page.
	dbFile, err := os.Open(db.Path())
	if err != nil {
		return false, fmt.Errorf("open db: %w", err)
	}
	defer dbFile.Close()
	dbFI, err := dbFile.Stat()
	if err != nil {
		return false, err
	}
	if dbFI.Size()%int64(pageSize) != 0 || dbFI.Size() == 0 {
		db.Logger.Warn("resume: database file is not page aligned, falling back to new generation")
		return false, nil
	}
	currentPageN := uint32(dbFI.Size() / int64(pageSize))

	// Structural continuity gate. A SQLite checkpoint rewrites the WAL in
	// place and preserves its file identity, while deleting and recreating the
	// WAL (which can lose shadowed frames) changes it. When an identity is
	// available, a changed identity means the WAL lineage was broken, so fall
	// back to a full new generation rather than risk dropping committed data.
	identityGateActive := false
	if wfi, err := os.Stat(db.WALPath()); err == nil {
		if currentIdentity, ok := internal.FileIdentity(wfi); ok && manifest.walIdentityOK {
			identityGateActive = true
			if currentIdentity != manifest.walIdentity {
				db.Logger.Warn("resume: wal file identity changed, frames may be lost, falling back to new generation")
				return false, nil
			}
		}
	}

	var bridge []walFrame
	// Hash the whole database file while scanning it so the continuity gate
	// below can tell a real checkpoint from an externally recreated WAL.
	dbHasher := xxhash.New()
	// Read the database in large chunks to avoid a syscall per page.
	chunkPages := 256
	chunk := make([]byte, chunkPages*pageSize)
	pageNo := uint32(1)
	for remaining := currentPageN; remaining > 0; {
		n := chunkPages
		if int(remaining) < n {
			n = int(remaining)
		}
		buf := chunk[:n*pageSize]
		if _, err := io.ReadFull(dbFile, buf); err != nil {
			return false, fmt.Errorf("read db pages %d-%d: %w", pageNo, pageNo+uint32(n)-1, err)
		}
		_, _ = dbHasher.Write(buf)
		for i := 0; i < n; i++ {
			pageBuf := buf[i*pageSize : (i+1)*pageSize]
			h := hashPage(pageBuf)
			if pageNo <= manifest.pageN && manifest.hashes[pageNo-1] == h {
				pageNo++
				continue // unchanged since the shadow WAL end
			}
			bridge = append(bridge, walFrame{pageNo: pageNo, page: append([]byte(nil), pageBuf...)})
			// Advance the manifest to the current database page in place so a
			// second full scan of the database is not required.
			manifest.apply(pageNo, pageBuf, 0)
			pageNo++
		}
		remaining -= uint32(n)
	}
	currentDBHash := dbHasher.Sum64()

	// Content continuity gate, used only when a file identity is unavailable
	// (e.g. Windows). A WAL salt restart folds the previous frames into the
	// database file only when a genuine checkpoint runs. If the database file
	// is byte-identical to its last known consistent state, no checkpoint
	// applied the shadowed frames, so the WAL may have been recreated and
	// those frames lost; fall back to a full new generation.
	if !identityGateActive && dbFI.Size() == manifest.dbSize && currentDBHash == manifest.dbHash {
		db.Logger.Warn("resume: wal restarted without a database checkpoint, falling back to new generation")
		return false, nil
	}

	// A valid WAL needs at least one commit frame. If nothing changed in the
	// database file itself, the live WAL still carries committed frames, so
	// emit a frame for the last page touched by the live WAL to anchor the
	// synthesized segment.
	if len(bridge) == 0 {
		if len(liveFrames) == 0 {
			db.Logger.Warn("resume: no changes and no live frames, falling back to new generation")
			return false, nil
		}
		last := liveFrames[len(liveFrames)-1]
		bridge = append(bridge, walFrame{pageNo: last.pageNo, page: append([]byte(nil), last.page...)})
	}

	index, _, err := db.CurrentShadowWALIndex(generation)
	if err != nil {
		return false, fmt.Errorf("current shadow wal index: %w", err)
	}
	bridgeIndex := index + 1
	mirrorIndex := index + 2
	walDir := db.ShadowWALDir(generation)
	bridgePath := filepath.Join(walDir, FormatWALPath(bridgeIndex))
	mirrorPath := filepath.Join(walDir, FormatWALPath(mirrorIndex))

	// Write both segments to temp files first and only rename them into place
	// once everything has been built, so a failed resume never leaves a
	// partially written shadow WAL behind.
	bridgeTmp := bridgePath + ".tmp"
	mirrorTmp := mirrorPath + ".tmp"
	defer os.Remove(bridgeTmp)
	defer os.Remove(mirrorTmp)

	if err := writeSynthesizedWAL(bridgeTmp, liveHdr, bo, bridge, currentPageN, pageSize, db.fileInfo); err != nil {
		return false, fmt.Errorf("write bridge wal: %w", err)
	}
	if err := writeWALMirror(mirrorTmp, db.WALPath(), liveCommitSize, db.fileInfo); err != nil {
		return false, fmt.Errorf("write mirror wal: %w", err)
	}

	// Validate both synthesized segments by reading them back before
	// committing them to the shadow WAL.
	if gotFrames, gotDBPageN, _, err := readCommittedWALFrames(bridgeTmp, pageSize, liveHdr); err != nil {
		return false, fmt.Errorf("validate bridge wal: %w", err)
	} else if gotDBPageN != int(currentPageN) || len(gotFrames) != len(bridge) {
		return false, fmt.Errorf("bridge wal validation mismatch")
	}
	if gotFrames, gotDBPageN, gotCommitSize, err := readCommittedWALFrames(mirrorTmp, pageSize, liveHdr); err != nil {
		return false, fmt.Errorf("validate mirror wal: %w", err)
	} else if gotDBPageN != liveDBPageN || gotCommitSize != liveCommitSize || len(gotFrames) != len(liveFrames) {
		return false, fmt.Errorf("mirror wal validation mismatch")
	}

	if err := os.Rename(bridgeTmp, bridgePath); err != nil {
		return false, fmt.Errorf("rename bridge wal: %w", err)
	}
	if err := os.Rename(mirrorTmp, mirrorPath); err != nil {
		return false, fmt.Errorf("rename mirror wal: %w", err)
	}

	db.Logger.Info("resume: bridged external wal restart within generation",
		"generation", generation, "bridge_index", bridgeIndex, "frames", len(bridge))

	// The manifest was advanced in place during the diff so it now describes
	// the current database file. Record the database file fingerprint and
	// fold in the live WAL frames (which may extend beyond the file size).
	manifest.dbSize = dbFI.Size()
	manifest.dbHash = currentDBHash
	manifest.refreshWALIdentity(db)
	maxPageNo := currentPageN
	for _, f := range liveFrames {
		manifest.apply(f.pageNo, f.page, 0)
		if f.pageNo > maxPageNo {
			maxPageNo = f.pageNo
		}
	}
	manifest.pageN = maxPageNo
	if err := manifest.persist(db); err != nil {
		return false, fmt.Errorf("persist page hash manifest: %w", err)
	}
	db.pageHashes = manifest
	db.lastDBSize = dbFI.Size()
	db.lastDBModTime = dbFI.ModTime()

	// Point the sync state at the mirror so subsequent appends are copied
	// onto the segment matching the live primary WAL.
	info.shadowWALPath = mirrorPath
	info.shadowWALSize = liveCommitSize
	info.restart = false
	return true, nil
}

// readCommittedWALFrames validates a WAL file and returns the frames up to and
// including the last commit record, along with the database page count claimed
// by that commit and the byte offset at which the committed portion ends.
//
// When expectHdr is non-nil, the WAL header must match it exactly.
func readCommittedWALFrames(filename string, pageSize int, expectHdr []byte) (frames []walFrame, dbPageN int, commitSize int64, err error) {
	f, err := os.Open(filename)
	if err != nil {
		return nil, 0, 0, err
	}
	defer f.Close()

	hdr := make([]byte, WALHeaderSize)
	if _, err := io.ReadFull(f, hdr); err != nil {
		return nil, 0, 0, fmt.Errorf("read wal header: %w", err)
	}
	if expectHdr != nil && !bytes.Equal(hdr, expectHdr) {
		return nil, 0, 0, fmt.Errorf("wal header mismatch")
	}

	bo, err := headerByteOrder(hdr)
	if err != nil {
		return nil, 0, 0, err
	}
	salt0 := binary.BigEndian.Uint32(hdr[16:])
	salt1 := binary.BigEndian.Uint32(hdr[20:])
	chksum0 := binary.BigEndian.Uint32(hdr[24:])
	chksum1 := binary.BigEndian.Uint32(hdr[28:])

	frameSize := WALFrameHeaderSize + pageSize
	frameBuf := make([]byte, frameSize)
	var offset int64 = WALHeaderSize
	for {
		n, readErr := io.ReadFull(f, frameBuf)
		if readErr == io.EOF || readErr == io.ErrUnexpectedEOF {
			break // partial frame at tail (in-progress write)
		} else if readErr != nil {
			return nil, 0, 0, readErr
		}

		frameSalt0 := binary.BigEndian.Uint32(frameBuf[8:])
		frameSalt1 := binary.BigEndian.Uint32(frameBuf[12:])
		if frameSalt0 != salt0 || frameSalt1 != salt1 {
			break // WAL was restarted within the file; stop at the boundary
		}

		got0 := binary.BigEndian.Uint32(frameBuf[16:])
		got1 := binary.BigEndian.Uint32(frameBuf[20:])
		chksum0, chksum1 = Checksum(bo, chksum0, chksum1, frameBuf[:8])
		chksum0, chksum1 = Checksum(bo, chksum0, chksum1, frameBuf[24:])
		if chksum0 != got0 || chksum1 != got1 {
			break // checksum failure: stop, frames before this remain valid
		}

		pageNo := binary.BigEndian.Uint32(frameBuf[0:])
		commitDBSize := binary.BigEndian.Uint32(frameBuf[4:])
		page := append([]byte(nil), frameBuf[24:]...)
		frames = append(frames, walFrame{pageNo: pageNo, page: page})
		offset += int64(n)

		if commitDBSize != 0 {
			dbPageN = int(commitDBSize)
			commitSize = offset
		}
	}

	if commitSize == 0 {
		return nil, 0, 0, fmt.Errorf("wal contains no committed frames")
	}
	// Drop any frames past the last commit.
	frameN := int((commitSize - WALHeaderSize) / int64(frameSize))
	return frames[:frameN], dbPageN, commitSize, nil
}

// writeSynthesizedWAL writes a valid WAL file using hdr and a single
// transaction whose frames carry the given pages. The final frame is marked as
// the commit record for a database of dbPageN pages.
func writeSynthesizedWAL(filename string, hdr []byte, bo binary.ByteOrder, frames []walFrame, dbPageN uint32, pageSize int, fileInfo os.FileInfo) error {
	f, err := internal.CreateFile(filename, fileInfo)
	if err != nil {
		return err
	}
	defer f.Close()

	if _, err := f.Write(hdr); err != nil {
		return err
	}

	chksum0 := binary.BigEndian.Uint32(hdr[24:])
	chksum1 := binary.BigEndian.Uint32(hdr[28:])
	salt0 := binary.BigEndian.Uint32(hdr[16:])
	salt1 := binary.BigEndian.Uint32(hdr[20:])

	for i, frame := range frames {
		commitDBSize := uint32(0)
		if i == len(frames)-1 {
			commitDBSize = dbPageN
		}

		frameHdr := make([]byte, WALFrameHeaderSize)
		binary.BigEndian.PutUint32(frameHdr[0:], frame.pageNo)
		binary.BigEndian.PutUint32(frameHdr[4:], commitDBSize)
		binary.BigEndian.PutUint32(frameHdr[8:], salt0)
		binary.BigEndian.PutUint32(frameHdr[12:], salt1)

		chksum0, chksum1 = Checksum(bo, chksum0, chksum1, frameHdr[:8])
		chksum0, chksum1 = Checksum(bo, chksum0, chksum1, frame.page)
		binary.BigEndian.PutUint32(frameHdr[16:], chksum0)
		binary.BigEndian.PutUint32(frameHdr[20:], chksum1)

		if _, err := f.Write(frameHdr); err != nil {
			return err
		} else if _, err := f.Write(frame.page); err != nil {
			return err
		}
	}

	if err := f.Sync(); err != nil {
		return err
	}
	return f.Close()
}

// writeWALMirror copies the committed prefix of the primary WAL file into a
// shadow WAL segment so the segment is byte-identical to the primary WAL.
func writeWALMirror(filename, walPath string, commitSize int64, fileInfo os.FileInfo) error {
	in, err := os.Open(walPath)
	if err != nil {
		return err
	}
	defer in.Close()

	out, err := internal.CreateFile(filename, fileInfo)
	if err != nil {
		return err
	}
	defer out.Close()

	if _, err := io.Copy(out, io.LimitReader(in, commitSize)); err != nil {
		return err
	}
	if err := out.Sync(); err != nil {
		return err
	}
	return out.Close()
}
