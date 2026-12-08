package tstorage

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"sync"
	"time"

	"github.com/nakabonne/tstorage/internal/cgroup"
	"github.com/nakabonne/tstorage/internal/timerpool"
)

var (
	ErrNoDataPoints = errors.New("no data points found")

	// Limit the concurrency for data ingestion to GOMAXPROCS, since this operation
	// is CPU bound, so there is no sense in running more than GOMAXPROCS concurrent
	// goroutines on data ingestion path.
	defaultWorkersLimit = cgroup.AvailableCPUs()

	partitionDirRegex = regexp.MustCompile(`^p-.+`)
)

// TimestampPrecision represents precision of timestamps. See WithTimestampPrecision
type TimestampPrecision string

const (
	Nanoseconds  TimestampPrecision = "ns"
	Microseconds TimestampPrecision = "us"
	Milliseconds TimestampPrecision = "ms"
	Seconds      TimestampPrecision = "s"

	defaultPartitionDuration  = 1 * time.Hour
	defaultRetention          = 336 * time.Hour
	defaultTimestampPrecision = Nanoseconds
	defaultWriteTimeout       = 30 * time.Second
	defaultWALBufferedSize    = 4096

	writablePartitionsNum = 2
	checkExpiredInterval  = time.Hour

	walDirName = "wal"
)

// Storage provides goroutine safe capabilities of insertion into and retrieval from the time-series storage.
type Storage interface {
	Reader
	// InsertRows ingests the given rows to the time-series storage.
	// If the timestamp is empty, it uses the machine's local timestamp in UTC.
	// The precision of timestamps is nanoseconds by default. It can be changed using WithTimestampPrecision.
	InsertRows(rows []Row) error
	// Close gracefully shutdowns by flushing any unwritten data to the underlying disk partition.
	Close() error
}

// Reader provides reading access to time series data.
type Reader interface {
	// Select gives back a list of data points that matches a set of the given metric and
	// labels within the given start-end range. Keep in mind that start is inclusive, end is exclusive,
	// and both must be Unix timestamp. ErrNoDataPoints will be returned if no data points found.
	Select(metric string, labels []Label, start, end int64) (points []*DataPoint, err error)
}

// Row includes a data point along with properties to identify a kind of metrics.
type Row struct {
	// The unique name of metric.
	// This field must be set.
	Metric string
	// An optional key-value properties to further detailed identification.
	Labels []Label
	// This field must be set.
	DataPoint
}

// DataPoint represents a data point, the smallest unit of time series data.
type DataPoint struct {
	// The actual value. This field must be set.
	Value float64
	// Unix timestamp.
	Timestamp int64
}

// Option is an optional setting for NewStorage.
type Option func(*storage)

// WithDataPath specifies the path to directory that stores time-series data.
// Use this to make time-series data persistent on disk.
//
// Defaults to empty string which means no data will get persisted.
func WithDataPath(dataPath string) Option {
	return func(s *storage) {
		s.dataPath = dataPath
	}
}

// WithPartitionDuration specifies the timestamp range of partitions.
// Once it exceeds the given time range, the new partition gets inserted.
//
// A partition is a chunk of time-series data with the timestamp range.
// It acts as a fully independent database containing all data
// points for its time range.
//
// Defaults to 1h
func WithPartitionDuration(duration time.Duration) Option {
	return func(s *storage) {
		s.partitionDuration = duration
	}
}

// WithRetention specifies when to remove old data.
// Data points will get automatically removed from the disk after a
// specified period of time after a disk partition was created.
// Defaults to 14d.
func WithRetention(retention time.Duration) Option {
	return func(s *storage) {
		s.retention = retention
	}
}

// WithTimestampPrecision specifies the precision of timestamps to be used by all operations.
//
// Defaults to Nanoseconds
func WithTimestampPrecision(precision TimestampPrecision) Option {
	return func(s *storage) {
		s.timestampPrecision = precision
	}
}

// WithWriteTimeout specifies the timeout to wait when workers are busy.
//
// The storage limits the number of concurrent goroutines to prevent from out of memory
// errors and CPU trashing even if too many goroutines attempt to write.
//
// Defaults to 30s.
func WithWriteTimeout(timeout time.Duration) Option {
	return func(s *storage) {
		s.writeTimeout = timeout
	}
}

// WithLogger specifies the logger to emit verbose output.
//
// Defaults to a logger implementation that does nothing.
func WithLogger(logger Logger) Option {
	return func(s *storage) {
		s.logger = logger
	}
}

// WithWAL specifies the buffered byte size before flushing a WAL file.
// The larger the size, the less frequently the file is written and more write performance at the expense of durability.
// Giving 0 means it writes to a file whenever data point comes in.
// Giving -1 disables using WAL.
//
// Defaults to 4096.
func WithWALBufferedSize(size int) Option {
	return func(s *storage) {
		s.walBufferedSize = size
	}
}

// NewStorage gives back a new storage, which stores time-series data in the process memory by default.
//
// Give the WithDataPath option for running as a on-disk storage. Specify a directory with data already exists,
// then it will be read as the initial data.
func NewStorage(opts ...Option) (Storage, error) {
	s := &storage{
		partitionList:      newPartitionList(),
		workersLimitCh:     make(chan struct{}, defaultWorkersLimit),
		partitionDuration:  defaultPartitionDuration,
		retention:          defaultRetention,
		timestampPrecision: defaultTimestampPrecision,
		writeTimeout:       defaultWriteTimeout,
		walBufferedSize:    defaultWALBufferedSize,
		wal:                &nopWAL{},
		logger:             &nopLogger{},
		doneCh:             make(chan struct{}, 0),
	}
	for _, opt := range opts {
		opt(s)
	}

	if s.inMemoryMode() {
		s.newPartition(nil, false)
		return s, nil
	}

	if err := os.MkdirAll(s.dataPath, fs.ModePerm); err != nil {
		return nil, fmt.Errorf("failed to make data directory %s: %w", s.dataPath, err)
	}

	walDir := filepath.Join(s.dataPath, walDirName)
	if s.walBufferedSize >= 0 {
		wal, err := newDiskWAL(walDir, s.walBufferedSize)
		if err != nil {
			return nil, err
		}
		s.wal = wal
	}

	// Read existent partitions from the disk.
	dirs, err := os.ReadDir(s.dataPath)
	if err != nil {
		return nil, fmt.Errorf("failed to open data directory: %w", err)
	}
	if len(dirs) == 0 {
		s.newPartition(nil, false)
		return s, nil
	}
	isPartitionDir := func(f fs.DirEntry) bool {
		return f.IsDir() && partitionDirRegex.MatchString(f.Name())
	}
	partitions := make([]partition, 0, len(dirs))
	for _, e := range dirs {
		if !isPartitionDir(e) {
			continue
		}
		path := filepath.Join(s.dataPath, e.Name())
		part, err := openDiskPartition(path, s.retention)
		if errors.Is(err, ErrNoDataPoints) {
			continue
		}
		if errors.Is(err, errInvalidPartition) {
			// It should be recovered by WAL
			continue
		}
		if err != nil {
			return nil, fmt.Errorf("failed to open disk partition for %s: %w", path, err)
		}
		partitions = append(partitions, part)
	}
	sort.Slice(partitions, func(i, j int) bool {
		return partitions[i].minTimestamp() < partitions[j].minTimestamp()
	})
	for _, p := range partitions {
		s.newPartition(p, false)
	}
	// Replay any WAL segments left behind by a crash. The segments stay on
	// disk as the durable record; recovered rows are only applied in memory.
	if err := s.recoverWAL(walDir); err != nil {
		return nil, fmt.Errorf("failed to recover WAL: %w", err)
	}
	// Make sure there is always a writable head partition.
	if err := s.newPartition(nil, false); err != nil {
		return nil, err
	}

	// periodically check and permanently remove expired partitions.
	go func() {
		ticker := time.NewTicker(checkExpiredInterval)
		defer ticker.Stop()
		for {
			select {
			case <-s.doneCh:
				return
			case <-ticker.C:
				err := s.removeExpiredPartitions()
				if err != nil {
					s.logger.Printf("%v\n", err)
				}
			}
		}
	}()
	return s, nil
}

type storage struct {
	partitionList partitionList

	walBufferedSize    int
	wal                wal
	partitionDuration  time.Duration
	retention          time.Duration
	timestampPrecision TimestampPrecision
	dataPath           string
	writeTimeout       time.Duration

	logger         Logger
	workersLimitCh chan struct{}
	// wg must be incremented to guarantee all writes are done gracefully.
	wg sync.WaitGroup

	// lifecycleMu coordinates WAL segment reclamation with in-flight inserts.
	// Every InsertRows holds a read lock for its whole append+tag window, so
	// many writers proceed concurrently; a background flush takes the write lock
	// only while deciding which segments are unreferenced. This guarantees a
	// segment that an insert just wrote to cannot be deleted before that insert
	// has tagged its partition, even if a punctuate closed the segment meanwhile.
	lifecycleMu sync.RWMutex

	doneCh chan struct{}
}

func (s *storage) InsertRows(rows []Row) error {
	s.wg.Add(1)
	defer s.wg.Done()

	insert := func() error {
		defer func() { <-s.workersLimitCh }()
		// Hold the lifecycle read lock for the whole append+tag window so no
		// background reclamation can remove a segment this write depends on.
		s.lifecycleMu.RLock()
		defer s.lifecycleMu.RUnlock()
		if err := s.ensureActiveHead(); err != nil {
			return err
		}
		iterator := s.partitionList.newIterator()
		n := s.partitionList.size()
		rowsToInsert := rows
		// Starting at the head partition, try to insert rows, and loop to insert outdated rows
		// into older partitions. Any rows more than `writablePartitionsNum` partitions out
		// of date are dropped.
		for i := 0; i < n && i < writablePartitionsNum; i++ {
			if len(rowsToInsert) == 0 {
				break
			}
			if !iterator.next() {
				break
			}
			outdatedRows, err := iterator.value().insertRows(rowsToInsert)
			if err != nil {
				return fmt.Errorf("failed to insert rows: %w", err)
			}
			rowsToInsert = outdatedRows
		}
		return nil
	}

	// Limit the number of concurrent goroutines to prevent from out of memory
	// errors and CPU trashing even if too many goroutines attempt to write.
	select {
	case s.workersLimitCh <- struct{}{}:
		return insert()
	default:
	}

	// Seems like all workers are busy; wait for up to writeTimeout

	t := timerpool.Get(s.writeTimeout)
	select {
	case s.workersLimitCh <- struct{}{}:
		timerpool.Put(t)
		return insert()
	case <-t.C:
		timerpool.Put(t)
		return fmt.Errorf("failed to write a data point in %s, since it is overloaded with %d concurrent writers",
			s.writeTimeout, defaultWorkersLimit)
	}
}

// ensureActiveHead ensures the head of partitionList is an active partition.
// If none, it creates a new one.
func (s *storage) ensureActiveHead() error {
	head := s.partitionList.getHead()
	if head != nil && head.active() {
		return nil
	}

	// All partitions seems to be inactive so add a new partition to the list.
	if err := s.newPartition(nil, true); err != nil {
		return err
	}
	go func() {
		if err := s.flushPartitions(); err != nil {
			s.logger.Printf("failed to flush in-memory partitions: %v", err)
		}
	}()
	return nil
}

func (s *storage) Select(metric string, labels []Label, start, end int64) ([]*DataPoint, error) {
	if metric == "" {
		return nil, fmt.Errorf("metric must be set")
	}
	if start >= end {
		return nil, fmt.Errorf("the given start is greater than end")
	}
	points := make([]*DataPoint, 0)

	// Iterate over all partitions from the newest one.
	iterator := s.partitionList.newIterator()
	for iterator.next() {
		part := iterator.value()
		if part == nil {
			return nil, fmt.Errorf("unexpected empty partition found")
		}
		if part.minTimestamp() == 0 {
			// Skip the partition that has no points.
			continue
		}
		if part.maxTimestamp() < start {
			// No need to keep going anymore
			break
		}
		if part.minTimestamp() > end {
			continue
		}
		ps, err := part.selectDataPoints(metric, labels, start, end)
		if errors.Is(err, ErrNoDataPoints) {
			continue
		}
		if err != nil {
			return nil, fmt.Errorf("failed to select data points: %w", err)
		}
		// in order to keep the order in ascending.
		points = append(ps, points...)
	}
	if len(points) == 0 {
		return nil, ErrNoDataPoints
	}
	return points, nil
}

func (s *storage) Close() error {
	s.wg.Wait()
	close(s.doneCh)
	if err := s.wal.flush(); err != nil {
		return fmt.Errorf("failed to flush buffered WAL: %w", err)
	}

	// TODO: Prevent from new goroutines calling InsertRows(), for graceful shutdown.

	// Make all writable partitions read-only by inserting as same number of those.
	for i := 0; i < writablePartitionsNum; i++ {
		if err := s.newPartition(nil, true); err != nil {
			return err
		}
	}
	if err := s.flushPartitions(); err != nil {
		return fmt.Errorf("failed to close storage: %w", err)
	}
	if err := s.removeExpiredPartitions(); err != nil {
		return fmt.Errorf("failed to remove expired partitions: %w", err)
	}
	// All partitions have been flushed, so WAL isn't needed anymore.
	if err := s.wal.removeAll(); err != nil {
		return fmt.Errorf("failed to remove WAL: %w", err)
	}
	return nil
}

func (s *storage) newPartition(p partition, punctuateWal bool) error {
	if p == nil {
		p = newMemoryPartition(s.wal, s.partitionDuration, s.timestampPrecision)
	}
	s.partitionList.insert(p)
	if punctuateWal {
		return s.wal.punctuate()
	}
	return nil
}

// flushPartitions persists all in-memory partitions ready to persisted.
// For the in-memory mode, just removes it from the partition list.
func (s *storage) flushPartitions() error {
	// Keep the first two partitions as is even if they are inactive,
	// to accept out-of-order data points.
	i := 0
	iterator := s.partitionList.newIterator()
	for iterator.next() {
		if i < writablePartitionsNum {
			i++
			continue
		}
		part := iterator.value()
		if part == nil {
			return fmt.Errorf("unexpected empty partition found")
		}
		memPart, ok := part.(*memoryPartition)
		if !ok {
			continue
		}

		if s.inMemoryMode() {
			if err := s.partitionList.remove(part); err != nil {
				return fmt.Errorf("failed to remove partition: %w", err)
			}
			continue
		}

		// Start swapping in-memory partition for disk one.
		// The disk partition will place at where in-memory one existed.

		dir := filepath.Join(s.dataPath, fmt.Sprintf("p-%d-%d", memPart.minTimestamp(), memPart.maxTimestamp()))
		if err := s.flush(dir, memPart); err != nil {
			return fmt.Errorf("failed to compact memory partition into %s: %w", dir, err)
		}
		newPart, err := openDiskPartition(dir, s.retention)
		if errors.Is(err, ErrNoDataPoints) {
			if err := s.partitionList.remove(part); err != nil {
				return fmt.Errorf("failed to remove partition: %w", err)
			}
			continue
		}
		if err != nil {
			return fmt.Errorf("failed to generate disk partition for %s: %w", dir, err)
		}
		if err := s.partitionList.swap(part, newPart); err != nil {
			return fmt.Errorf("failed to swap partitions: %w", err)
		}
	}

	// Reclaim WAL segments whose data is now fully persisted. A segment may back
	// more than one in-memory partition when out-of-order rows were pushed down,
	// so it can only be deleted once no remaining in-memory partition references
	// it and it is no longer the active segment. The write lock waits for every
	// in-flight insert to finish its append+tag window before removing anything.
	s.lifecycleMu.Lock()
	defer s.lifecycleMu.Unlock()
	return s.reclaimWALSegments()
}

// reclaimWALSegments deletes every WAL segment that is not the active segment
// and is not referenced by any in-memory partition still in the partition list.
func (s *storage) reclaimWALSegments() error {
	referenced := map[uint32]struct{}{}
	iterator := s.partitionList.newIterator()
	for iterator.next() {
		if memPart, ok := iterator.value().(*memoryPartition); ok {
			for _, idx := range memPart.backingWALSegments() {
				referenced[idx] = struct{}{}
			}
		}
	}
	active, hasActive := s.wal.activeIndex()

	onDisk, err := s.wal.segmentIndices()
	if err != nil {
		return err
	}
	for _, idx := range onDisk {
		if hasActive && idx == active {
			continue
		}
		if _, inUse := referenced[idx]; inUse {
			continue
		}
		if err := s.wal.removeSegment(idx); err != nil {
			return fmt.Errorf("failed to remove WAL segment %d: %w", idx, err)
		}
	}
	return nil
}

// flush compacts the data points in the given partition and flushes them to the given directory.
func (s *storage) flush(dirPath string, m *memoryPartition) error {
	if dirPath == "" {
		return fmt.Errorf("dir path is required")
	}

	if err := os.MkdirAll(dirPath, fs.ModePerm); err != nil {
		return fmt.Errorf("failed to make directory %q: %w", dirPath, err)
	}

	f, err := os.Create(filepath.Join(dirPath, dataFileName))
	if err != nil {
		return fmt.Errorf("failed to create file %q: %w", dirPath, err)
	}
	encoder := newSeriesEncoder(f)

	metrics := map[string]diskMetric{}
	m.metrics.Range(func(key, value interface{}) bool {
		mt, ok := value.(*memoryMetric)
		if !ok {
			s.logger.Printf("unknown value found\n")
			return false
		}
		offset, err := f.Seek(0, io.SeekCurrent)
		if err != nil {
			s.logger.Printf("failed to set file offset of metric %q: %v\n", mt.name, err)
			return false
		}

		if err := mt.encodeAllPoints(encoder); err != nil {
			s.logger.Printf("failed to encode a data point that metric is %q: %v\n", mt.name, err)
			return false
		}

		if err := encoder.flush(); err != nil {
			s.logger.Printf("failed to flush data points that metric is %q: %v\n", mt.name, err)
			return false
		}

		totalNumPoints := mt.size + int64(len(mt.outOfOrderPoints))
		metrics[mt.name] = diskMetric{
			Name:          mt.name,
			Offset:        offset,
			MinTimestamp:  mt.minTimestamp,
			MaxTimestamp:  mt.maxTimestamp,
			NumDataPoints: totalNumPoints,
		}
		return true
	})

	// Force every data byte onto disk before the meta file is written. The meta
	// file is the marker that the partition is complete; it must not be able to
	// appear while the data it points at is still only in the page cache.
	if err := f.Sync(); err != nil {
		f.Close()
		return fmt.Errorf("failed to sync data file %q: %w", dirPath, err)
	}
	if err := f.Close(); err != nil {
		return fmt.Errorf("failed to close data file %q: %w", dirPath, err)
	}

	b, err := json.Marshal(&meta{
		MinTimestamp:  m.minTimestamp(),
		MaxTimestamp:  m.maxTimestamp(),
		NumDataPoints: m.size(),
		Metrics:       metrics,
		CreatedAt:     time.Now(),
	})
	if err != nil {
		return fmt.Errorf("failed to encode metadata: %w", err)
	}

	// It should write the meta file at last because what valid meta file exists proves the disk partition is valid.
	metaPath := filepath.Join(dirPath, metaFileName)
	if err := os.WriteFile(metaPath, b, fs.ModePerm); err != nil {
		return fmt.Errorf("failed to write metadata to %s: %w", metaPath, err)
	}
	// Persist both the meta file and the partition directory entry. Only after
	// this is it safe to delete the WAL segment(s) backing this partition.
	if mf, err := os.Open(metaPath); err == nil {
		if err := mf.Sync(); err != nil {
			mf.Close()
			return fmt.Errorf("failed to sync metadata file %s: %w", metaPath, err)
		}
		mf.Close()
	}
	if err := syncDir(dirPath); err != nil {
		return fmt.Errorf("failed to sync partition directory %q: %w", dirPath, err)
	}
	if err := syncDir(s.dataPath); err != nil {
		return fmt.Errorf("failed to sync data directory %q: %w", s.dataPath, err)
	}
	return nil
}

func (s *storage) removeExpiredPartitions() error {
	expiredList := make([]partition, 0)
	iterator := s.partitionList.newIterator()
	for iterator.next() {
		part := iterator.value()
		if part == nil {
			return fmt.Errorf("unexpected nil partition found")
		}
		if part.expired() {
			expiredList = append(expiredList, part)
		}
	}

	for i := range expiredList {
		if err := s.partitionList.remove(expiredList[i]); err != nil {
			return fmt.Errorf("failed to remove expired partition")
		}
	}
	return nil
}

// recoverWAL replays the rows left in WAL segments after a crash.
//
// It is deliberately non-destructive and idempotent:
//   - Recovered rows are only applied in memory; they are never appended to the
//     WAL again, so the on-disk segments remain the single durable copy. This
//     means being killed again before a background flush cannot lose samples
//     that were already acknowledged, and reopening the same directory replays
//     the exact same rows without producing duplicates.
//   - Each in-memory partition remembers which segment indices back it. A
//     segment is deleted only after that partition has been compacted into a
//     fully fsynced disk partition, so a segment whose data is already on disk
//     cannot be replayed a second time on top of it.
//   - A torn or zero-filled tail only truncates the single newest segment;
//     every fully written block, and every other segment, is still recovered.
func (s *storage) recoverWAL(walDir string) error {
	reader, err := newDiskWALReader(walDir)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	if err := reader.readAll(); err != nil {
		return fmt.Errorf("failed to read WAL: %w", err)
	}

	// Timestamp ranges already held by complete disk partitions. A directory
	// written by an older version can keep a WAL segment whose partition was
	// already compacted to disk; replaying it would duplicate those points. Disk
	// partitions are immutable and complete (a valid meta file is written last),
	// so any recovered row whose timestamp falls inside one of these ranges is
	// already durable on disk and must be skipped rather than re-inserted.
	coverage := s.diskTimestampCoverage()

	for _, seg := range reader.ordered {
		rows := seg.rows
		if len(coverage) > 0 && len(rows) > 0 {
			// Fast paths based on the segment's timestamp span. A segment holds
			// one partition's rows, so it is normally either entirely covered by
			// disk partitions (a stale segment from an old version) or entirely
			// uncovered (new data). Only a straddling segment pays the per-row
			// cost of a binary search.
			minTS, maxTS := rows[0].Timestamp, rows[0].Timestamp
			for _, row := range rows[1:] {
				if row.Timestamp < minTS {
					minTS = row.Timestamp
				}
				if row.Timestamp > maxTS {
					maxTS = row.Timestamp
				}
			}
			switch {
			case !rangeOverlaps(coverage, minTS, maxTS):
				// New data not yet on disk: replay the whole segment unchanged.
			case rangeFullyContains(coverage, minTS, maxTS):
				// Every point is already durable in a disk partition: skip it.
				continue
			default:
				filtered := rows[:0]
				for _, row := range rows {
					if !rangeContains(coverage, row.Timestamp) {
						filtered = append(filtered, row)
					}
				}
				rows = filtered
			}
		}
		if len(rows) == 0 {
			continue
		}
		if err := s.applyRecoveredRows(rows, seg.index); err != nil {
			return fmt.Errorf("failed to recover WAL segment %d: %w", seg.index, err)
		}
	}
	return nil
}

// timeRange is a closed [min, max] timestamp interval.
type timeRange struct {
	min, max int64
}

// diskTimestampCoverage returns the closed timestamp intervals of every disk
// partition, sorted by minimum timestamp. Disk partitions never overlap in a
// healthy directory, but the slice is merged defensively so contains() stays
// correct even if an older crash left overlapping ranges.
func (s *storage) diskTimestampCoverage() []timeRange {
	var ranges []timeRange
	iterator := s.partitionList.newIterator()
	for iterator.next() {
		if _, ok := iterator.value().(*diskPartition); ok {
			ranges = append(ranges, timeRange{
				min: iterator.value().minTimestamp(),
				max: iterator.value().maxTimestamp(),
			})
		}
	}
	sort.Slice(ranges, func(i, j int) bool { return ranges[i].min < ranges[j].min })

	merged := ranges[:0]
	for _, r := range ranges {
		if n := len(merged); n > 0 && r.min <= merged[n-1].max+1 {
			if r.max > merged[n-1].max {
				merged[n-1].max = r.max
			}
			continue
		}
		merged = append(merged, r)
	}
	return merged
}

// rangeContains reports whether ts belongs to one of the sorted, disjoint ranges.
func rangeContains(ranges []timeRange, ts int64) bool {
	i := sort.Search(len(ranges), func(i int) bool { return ranges[i].max >= ts })
	return i < len(ranges) && ts >= ranges[i].min
}

// rangeOverlaps reports whether the closed interval [lo, hi] intersects any range.
func rangeOverlaps(ranges []timeRange, lo, hi int64) bool {
	i := sort.Search(len(ranges), func(i int) bool { return ranges[i].max >= lo })
	return i < len(ranges) && ranges[i].min <= hi
}

// rangeFullyContains reports whether every point in the closed interval
// [lo, hi] lies inside the coverage (the ranges are pre-merged and disjoint).
func rangeFullyContains(ranges []timeRange, lo, hi int64) bool {
	i := sort.Search(len(ranges), func(i int) bool { return ranges[i].max >= lo })
	return i < len(ranges) && ranges[i].min <= lo && ranges[i].max >= hi
}

// applyRecoveredRows inserts rows replayed from one WAL segment into the
// in-memory partitions without touching the WAL, tagging every partition that
// receives rows with the segment's index. The routing mirrors InsertRows:
// start at the head partition and push out-of-order rows into the next, older
// writable partition; rows older than the writable window are dropped exactly
// as a live insert would drop them.
func (s *storage) applyRecoveredRows(rows []Row, segIndex uint32) error {
	if err := s.ensureRecoveryHead(); err != nil {
		return err
	}
	iterator := s.partitionList.newIterator()
	n := s.partitionList.size()
	rowsToInsert := rows
	for i := 0; i < n && i < writablePartitionsNum && len(rowsToInsert) > 0; i++ {
		if !iterator.next() {
			break
		}
		part := iterator.value()
		memPart, ok := part.(*memoryPartition)
		if !ok {
			// A disk partition is immutable. A surviving segment never overlaps
			// one because a segment is deleted as soon as its partition is
			// compacted to disk, so any rows left here fall outside the writable
			// window and are dropped, matching live insert semantics.
			break
		}
		rowsToInsert = memPart.insertRowsForRecovery(rowsToInsert)
		memPart.addWALSegment(segIndex)
	}
	return nil
}

// ensureRecoveryHead makes sure the head is an active in-memory partition.
// Unlike ensureActiveHead it never triggers a background flush: recovery runs
// single-threaded before the storage starts accepting writes.
func (s *storage) ensureRecoveryHead() error {
	head := s.partitionList.getHead()
	if head != nil && head.active() {
		if _, ok := head.(*memoryPartition); ok {
			return nil
		}
	}
	return s.newPartition(nil, false)
}

func (s *storage) inMemoryMode() bool {
	return s.dataPath == ""
}
