package tstorage

import (
	"bufio"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"math"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"sync"
	"sync/atomic"

	"github.com/golang/snappy"
)

// diskWAL contains multiple segment files. One segment is responsible for one partition.
// They can be easily sorted because they are named using the created timestamp.
// Macro layout is like:
/*
  .wal/
  ├── 0
  └── 1
*/
type diskWAL struct {
	dir          string
	bufferedSize int
	// Buffered-writer to the active segment
	w *bufio.Writer
	// Snappy streaming writer
	sw *snappy.Writer
	// File descriptor to the active segment
	fd    *os.File
	index uint32
	mu    sync.Mutex
}

func newDiskWAL(dir string, bufferedSize int) (wal, error) {
	if err := os.MkdirAll(dir, fs.ModePerm); err != nil {
		return nil, fmt.Errorf("failed to make WAL dir: %w", err)
	}
	w := &diskWAL{
		dir:          dir,
		bufferedSize: bufferedSize,
	}
	// A storage can be reopened on top of a directory left behind by a crash.
	// Resume numbering past every segment already on disk so a new segment never
	// collides with, or overwrites, data that recovery still has to replay.
	next, err := w.nextSegmentIndex()
	if err != nil {
		return nil, err
	}
	atomic.StoreUint32(&w.index, next)
	f, err := w.createSegmentFile(dir)
	if err != nil {
		return nil, err
	}
	w.initWriter(f)
	if err := syncDir(dir); err != nil {
		return nil, fmt.Errorf("failed to sync WAL directory: %w", err)
	}

	return w, nil
}

// nextSegmentIndex returns the index a newly created segment has to use,
// which is one greater than the highest numeric segment name in dir.
// It returns 0 when the directory is empty.
func (w *diskWAL) nextSegmentIndex() (uint32, error) {
	files, err := os.ReadDir(w.dir)
	if err != nil {
		return 0, fmt.Errorf("failed to read WAL directory: %w", err)
	}
	var highest uint32
	for _, f := range files {
		if f.IsDir() {
			continue
		}
		idx, err := strconv.Atoi(f.Name())
		if err != nil || idx < 0 {
			// Unknown entry; the on-disk format only ever uses integer names.
			continue
		}
		if uint32(idx) >= highest {
			highest = uint32(idx) + 1
		}
	}
	return highest, nil
}

// syncDir persists directory entry changes (file creation/removal) to disk.
// fsync on a file alone does not guarantee its directory entry survives a crash.
func syncDir(dir string) error {
	d, err := os.Open(dir)
	if err != nil {
		return err
	}
	defer d.Close()
	return d.Sync()
}

// initWriter sets up the writer chain: bufio.Writer → snappy.Writer → os.File.
func (w *diskWAL) initWriter(f *os.File) {
	w.fd = f
	w.sw = snappy.NewBufferedWriter(f)
	w.w = bufio.NewWriterSize(w.sw, w.bufferedSize)
}

// closeWriter flushes, fsyncs and closes the entire writer chain.
func (w *diskWAL) closeWriter() error {
	if err := w.w.Flush(); err != nil {
		return fmt.Errorf("failed to flush buffered-data into the underlying WAL file: %w", err)
	}
	if err := w.sw.Close(); err != nil {
		return fmt.Errorf("failed to close snappy writer: %w", err)
	}
	if err := w.fd.Sync(); err != nil {
		return fmt.Errorf("failed to sync WAL file: %w", err)
	}
	return w.fd.Close()
}

// append appends the given entry to the end of a file via the file descriptor it has.
// It returns the index of the segment the rows were written to.
func (w *diskWAL) append(op walOperation, rows []Row) (uint32, bool, error) {
	w.mu.Lock()
	defer w.mu.Unlock()

	// The active segment index is captured while holding the lock, so it always
	// reflects the exact file this call's bytes land in even if a punctuate runs
	// immediately afterwards.
	segmentIndex := atomic.LoadUint32(&w.index) - 1

	switch op {
	case operationInsert:
		for _, row := range rows {
			// Write the operation type
			if err := w.w.WriteByte(byte(op)); err != nil {
				return 0, false, fmt.Errorf("failed to write operation: %w", err)
			}
			name := marshalMetricName(row.Metric, row.Labels)
			// Write the length of the metric name
			lBuf := make([]byte, binary.MaxVarintLen64)
			n := binary.PutUvarint(lBuf, uint64(len(name)))
			if _, err := w.w.Write(lBuf[:n]); err != nil {
				return 0, false, fmt.Errorf("failed to write the length of the metric name: %w", err)
			}
			// Write the metric name
			if _, err := w.w.WriteString(name); err != nil {
				return 0, false, fmt.Errorf("failed to write the metric name: %w", err)
			}
			// Write the timestamp
			tsBuf := make([]byte, binary.MaxVarintLen64)
			n = binary.PutVarint(tsBuf, row.DataPoint.Timestamp)
			if _, err := w.w.Write(tsBuf[:n]); err != nil {
				return 0, false, fmt.Errorf("failed to write the timestamp: %w", err)
			}
			// Write the value
			vBuf := make([]byte, binary.MaxVarintLen64)
			n = binary.PutUvarint(vBuf, math.Float64bits(row.DataPoint.Value))
			if _, err := w.w.Write(vBuf[:n]); err != nil {
				return 0, false, fmt.Errorf("failed to write the value: %w", err)
			}
		}
	default:
		return 0, false, fmt.Errorf("unknown operation %v given", op)
	}
	if w.bufferedSize == 0 {
		if err := w.flush(); err != nil {
			return 0, false, err
		}
	}

	return segmentIndex, true, nil
}

// flush flushes all buffered entries to the underlying file and forces the
// file content to disk (fsync). Without the fsync, WithWALBufferedSize(0)
// could return from InsertRows while the bytes only lived in the OS page
// cache, so a power loss would still lose acknowledged samples.
func (w *diskWAL) flush() error {
	if err := w.w.Flush(); err != nil {
		return fmt.Errorf("failed to flush buffered-data into the underlying WAL file: %w", err)
	}
	if err := w.sw.Flush(); err != nil {
		return fmt.Errorf("failed to flush snappy writer: %w", err)
	}
	if err := w.fd.Sync(); err != nil {
		return fmt.Errorf("failed to sync WAL file: %w", err)
	}
	return nil
}

// punctuate set boundary and creates a new segment.
func (w *diskWAL) punctuate() error {
	w.mu.Lock()
	defer w.mu.Unlock()
	if err := w.closeWriter(); err != nil {
		return err
	}
	f, err := w.createSegmentFile(w.dir)
	if err != nil {
		return err
	}
	w.initWriter(f)
	// Make the new segment's directory entry durable as well.
	if err := syncDir(w.dir); err != nil {
		return fmt.Errorf("failed to sync WAL directory: %w", err)
	}
	return nil
}

// truncateOldest removes only the oldest segment. Segments are named by a
// monotonically increasing index, so "oldest" is the numerically smallest
// name, never the lexicographically smallest directory entry (which would
// wrongly pick e.g. "10" before "2").
func (w *diskWAL) removeOldest() error {
	w.mu.Lock()
	defer w.mu.Unlock()
	files, err := os.ReadDir(w.dir)
	if err != nil {
		return fmt.Errorf("failed to read WAL directory: %w", err)
	}
	oldest := ""
	oldestIdx := uint32(0)
	found := false
	for _, f := range files {
		if f.IsDir() {
			continue
		}
		idx, err := strconv.Atoi(f.Name())
		if err != nil || idx < 0 {
			continue
		}
		if !found || uint32(idx) < oldestIdx {
			found, oldest, oldestIdx = true, f.Name(), uint32(idx)
		}
	}
	if !found {
		return fmt.Errorf("no segment found")
	}
	if err := os.Remove(filepath.Join(w.dir, oldest)); err != nil {
		return fmt.Errorf("failed to remove oldest WAL segment %q: %w", oldest, err)
	}
	// Persist the removal so a crash cannot resurrect a segment whose data was
	// already compacted into a disk partition (which would create duplicates).
	if err := syncDir(w.dir); err != nil {
		return fmt.Errorf("failed to sync WAL directory: %w", err)
	}
	return nil
}

// activeIndex reports the index of the segment currently being appended to.
func (w *diskWAL) activeIndex() (uint32, bool) {
	return atomic.LoadUint32(&w.index) - 1, true
}

// segmentIndices lists the indices of the segment files currently on disk,
// ordered oldest first.
func (w *diskWAL) segmentIndices() ([]uint32, error) {
	entries, err := os.ReadDir(w.dir)
	if err != nil {
		return nil, fmt.Errorf("failed to read WAL directory: %w", err)
	}
	indices := make([]uint32, 0, len(entries))
	for _, e := range entries {
		if e.IsDir() {
			continue
		}
		idx, err := strconv.Atoi(e.Name())
		if err != nil || idx < 0 {
			continue
		}
		indices = append(indices, uint32(idx))
	}
	sort.Slice(indices, func(i, j int) bool { return indices[i] < indices[j] })
	return indices, nil
}

// removeSegment removes one specific segment by index. It never removes the
// segment currently open for writing; callers only delete segments that have
// already been closed and whose data has been compacted into a disk partition.
func (w *diskWAL) removeSegment(index uint32) error {
	w.mu.Lock()
	defer w.mu.Unlock()
	if active, ok := w.activeIndex(); ok && index == active {
		// Never delete the segment still open for writing.
		return nil
	}
	path := filepath.Join(w.dir, strconv.FormatUint(uint64(index), 10))
	if _, err := os.Stat(path); err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return nil
		}
		return fmt.Errorf("failed to stat WAL segment %d: %w", index, err)
	}
	if err := os.Remove(path); err != nil {
		return fmt.Errorf("failed to remove WAL segment %d: %w", index, err)
	}
	if err := syncDir(w.dir); err != nil {
		return fmt.Errorf("failed to sync WAL directory: %w", err)
	}
	return nil
}

// removeAll removes all segment files, keeping the WAL directory itself.
func (w *diskWAL) removeAll() error {
	w.mu.Lock()
	defer w.mu.Unlock()
	// Best-effort flush/close of the writer chain before removing files.
	_ = w.w.Flush()
	_ = w.sw.Close()
	if w.fd != nil {
		if err := w.fd.Close(); err != nil {
			return err
		}
		w.fd = nil
	}
	files, err := os.ReadDir(w.dir)
	if err != nil {
		return fmt.Errorf("failed to read WAL directory: %w", err)
	}
	for _, f := range files {
		if f.IsDir() {
			continue
		}
		if err := os.Remove(filepath.Join(w.dir, f.Name())); err != nil {
			return fmt.Errorf("failed to remove WAL segment %q: %w", f.Name(), err)
		}
	}
	// Persist the unlinks so a following crash cannot bring the segments back.
	if err := syncDir(w.dir); err != nil {
		return fmt.Errorf("failed to sync WAL directory: %w", err)
	}
	return nil
}

// refresh removes all segment files and makes a new segment.
func (w *diskWAL) refresh() error {
	if err := w.removeAll(); err != nil {
		return err
	}
	w.mu.Lock()
	defer w.mu.Unlock()

	atomic.StoreUint32(&w.index, 0)
	f, err := w.createSegmentFile(w.dir)
	if err != nil {
		return err
	}
	w.initWriter(f)
	if err := syncDir(w.dir); err != nil {
		return fmt.Errorf("failed to sync WAL directory: %w", err)
	}
	return nil
}

// createSegmentFile creates a new file with the name of the numbering index.
func (w *diskWAL) createSegmentFile(dir string) (*os.File, error) {
	name := strconv.Itoa(int(atomic.LoadUint32(&w.index)))
	f, err := os.OpenFile(filepath.Join(dir, name), os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0644)
	if err != nil {
		return nil, fmt.Errorf("failed to create segment file: %w", err)
	}
	atomic.AddUint32(&w.index, 1)
	return f, nil
}

type walRecord struct {
	op  walOperation
	row Row
}

// recoveredSegment holds the rows that could be decoded from one WAL segment.
type recoveredSegment struct {
	index uint32
	name  string
	rows  []Row
}

type diskWALReader struct {
	dir string
	// ordered are the segment files on disk, oldest index first.
	ordered []recoveredSegment
	// rowsToInsert is the flattened view of every recovered row. It is kept so
	// callers that only need the full set do not have to care about boundaries.
	rowsToInsert []Row
}

func newDiskWALReader(dir string) (*diskWALReader, error) {
	entries, err := os.ReadDir(dir)
	if err != nil {
		return nil, fmt.Errorf("failed to read the WAL dir: %w", err)
	}

	ordered := make([]recoveredSegment, 0, len(entries))
	for _, e := range entries {
		if e.IsDir() {
			return nil, fmt.Errorf("unexpected directory found under the WAL directory: %s", e.Name())
		}
		// Segment files are named by their monotonically increasing integer
		// index. Any other entry is unknown to the on-disk format.
		idx, err := strconv.Atoi(e.Name())
		if err != nil || idx < 0 {
			continue
		}
		ordered = append(ordered, recoveredSegment{index: uint32(idx), name: e.Name()})
	}
	// Numeric, not lexicographic, order: "10" must come after "2".
	sort.Slice(ordered, func(i, j int) bool { return ordered[i].index < ordered[j].index })

	return &diskWALReader{
		dir:          dir,
		ordered:      ordered,
		rowsToInsert: make([]Row, 0),
	}, nil
}

// readAll reads every segment, oldest first. A crash can leave the newest
// segment with a half-written snappy block or a trailing page of zeros. Such
// a tail is unreadable, but every fully written block before it is still
// valid; readAll keeps those rows, stops reading that single segment and moves
// on to the next independent segment instead of discarding everything after it.
func (f *diskWALReader) readAll() error {
	for i := range f.ordered {
		seg := &f.ordered[i]
		rows, err := f.readSegment(seg.name)
		if err != nil {
			return err
		}
		seg.rows = rows
		f.rowsToInsert = append(f.rowsToInsert, rows...)
	}
	return nil
}

// readSegment decodes one segment file. A torn or zero-filled tail only ends
// the segment early; the rows already decoded from complete blocks are kept.
func (f *diskWALReader) readSegment(name string) ([]Row, error) {
	fd, err := os.Open(filepath.Join(f.dir, name))
	if err != nil {
		return nil, fmt.Errorf("failed to open WAL segment file %q: %w", name, err)
	}
	defer fd.Close()

	segment := &segment{
		r: bufio.NewReader(snappy.NewReader(fd)),
	}
	rows := make([]Row, 0)
	for segment.next() {
		rec := segment.record()
		if rec.op == operationInsert {
			rows = append(rows, rec.row)
		}
	}
	readErr := segment.error()
	switch {
	case readErr == nil,
		errors.Is(readErr, io.EOF),
		errors.Is(readErr, io.ErrUnexpectedEOF),
		errors.Is(readErr, snappy.ErrCorrupt):
		// Expected for the segment that was being written when the process died.
		return rows, nil
	default:
		return nil, fmt.Errorf("encountered an error while reading WAL segment file %q: %w", name, readErr)
	}
}

// segment represents a segment file.
type segment struct {
	r *bufio.Reader
	// FIXME: Use interface to support other operation type
	current walRecord
	err     error
}

func (f *segment) next() bool {
	op, err := f.r.ReadByte()
	if errors.Is(err, io.EOF) {
		return false
	}
	if err != nil {
		f.err = err
		return false
	}
	switch walOperation(op) {
	case operationInsert:
		// Read the length of metric name.
		metricLen, err := binary.ReadUvarint(f.r)
		if err != nil {
			f.err = fmt.Errorf("failed to read the length of metric name: %w", err)
			return false
		}
		// Read the metric name.
		metric := make([]byte, int(metricLen))
		if _, err := io.ReadFull(f.r, metric); err != nil {
			f.err = fmt.Errorf("failed to read the metric name: %w", err)
			return false
		}
		// Read timestamp.
		ts, err := binary.ReadVarint(f.r)
		if err != nil {
			f.err = fmt.Errorf("failed to read timestamp: %w", err)
			return false
		}
		// Read value.
		val, err := binary.ReadUvarint(f.r)
		if err != nil {
			f.err = fmt.Errorf("failed to read value: %w", err)
			return false
		}
		f.current = walRecord{
			op: walOperation(op),
			row: Row{
				Metric: string(metric),
				DataPoint: DataPoint{
					Timestamp: ts,
					Value:     math.Float64frombits(val),
				},
			},
		}
	default:
		f.err = fmt.Errorf("unknown operation %v found", op)
		return false
	}

	return true
}

// error gives back an error if it has been facing an error while reading.
func (f *segment) error() error {
	return f.err
}

func (f *segment) record() *walRecord {
	return &f.current
}
