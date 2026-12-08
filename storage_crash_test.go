package tstorage

import (
	"os"
	"path/filepath"
	"strconv"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

const testBase = int64(1_600_000_000)

func crashLabels(s int) []Label {
	return []Label{{Name: "instance", Value: "node-" + strconv.Itoa(s)}}
}

func crashOpen(t *testing.T, dir string) Storage {
	t.Helper()
	st, err := NewStorage(
		WithDataPath(dir),
		WithTimestampPrecision(Seconds),
		WithPartitionDuration(time.Hour),
		WithWALBufferedSize(0),
	)
	require.NoError(t, err)
	return st
}

func crashIngest(t *testing.T, st Storage, from, to int64, nSeries int) {
	t.Helper()
	for ts := from; ts < to; ts += 30 {
		rows := make([]Row, nSeries)
		for s := range rows {
			rows[s] = Row{
				Metric: "http_requests",
				Labels: crashLabels(s),
				DataPoint: DataPoint{
					Timestamp: ts,
					Value:     float64(ts - testBase + int64(s)),
				},
			}
		}
		require.NoError(t, st.InsertRows(rows))
	}
}

func crashVerify(t *testing.T, dir string, upto int64, nSeries int) {
	t.Helper()
	st := crashOpen(t, dir)
	for s := 0; s < nSeries; s++ {
		pts, err := st.Select("http_requests", crashLabels(s), testBase, upto+3600)
		if err != nil && err != ErrNoDataPoints {
			t.Fatalf("series %d select: %v", s, err)
		}
		seen := make(map[int64]int, len(pts))
		values := make(map[int64]float64, len(pts))
		for _, p := range pts {
			seen[p.Timestamp]++
			values[p.Timestamp] = p.Value
		}
		for ts := testBase; ts < upto; ts += 30 {
			want := float64(ts - testBase + int64(s))
			switch seen[ts] {
			case 0:
				t.Errorf("series %d: missing point at %d", s, ts)
			case 1:
				if values[ts] != want {
					t.Errorf("series %d ts %d: value changed, got %v want %v", s, ts, values[ts], want)
				}
			default:
				t.Errorf("series %d: duplicated point at %d (count=%d)", s, ts, seen[ts])
			}
		}
	}
}

// TestStorage_CrashRecovery_MultiRound replays the exact production failure:
// several rounds of "ingest, die without Close, reopen", where each reopen must
// preserve every previously acknowledged sample exactly once, and a final
// graceful Close + reopen must keep the same property.
func TestStorage_CrashRecovery_MultiRound(t *testing.T) {
	dir := t.TempDir()
	const nSeries = 40

	type round struct {
		from, to int64
	}
	rounds := []round{
		{testBase, testBase + 4*3600},               // 4h, spans several partitions
		{testBase + 4*3600, testBase + 5*3600},      // +1h
		{testBase + 5*3600, testBase + 5*3600 + 30}, // one more batch
	}
	var upto int64
	for _, r := range rounds {
		st := crashOpen(t, dir)
		crashIngest(t, st, r.from, r.to, nSeries)
		// Give the background partition flush time to run, then simulate a hard
		// crash by dropping the storage handle without calling Close.
		time.Sleep(100 * time.Millisecond)
		upto = r.to
		crashVerify(t, dir, upto, nSeries)
	}

	// Final graceful Close followed by a fresh open must still return every
	// point exactly once.
	st := crashOpen(t, dir)
	require.NoError(t, st.Close())
	crashVerify(t, dir, upto, nSeries)
}

// TestStorage_CrashRecovery_TornAndZeroTail ensures a half-written snappy block
// or a trailing page of zeros in the newest segment only truncates that tail;
// every fully written record is still recovered and nothing is duplicated.
func TestStorage_CrashRecovery_TornAndZeroTail(t *testing.T) {
	dir := t.TempDir()
	st := crashOpen(t, dir)
	crashIngest(t, st, testBase, testBase+2*3600, 10)
	time.Sleep(50 * time.Millisecond)

	walDir := filepath.Join(dir, walDirName)
	entries, err := os.ReadDir(walDir)
	require.NoError(t, err)
	require.NotEmpty(t, entries)
	// Corrupt the active (highest index) segment's tail, mirroring crashsim.
	var newest string
	var newestIdx = -1
	for _, e := range entries {
		if idx, err := strconv.Atoi(e.Name()); err == nil && idx > newestIdx {
			newestIdx, newest = idx, e.Name()
		}
	}
	f, err := os.OpenFile(filepath.Join(walDir, newest), os.O_APPEND|os.O_WRONLY, 0)
	require.NoError(t, err)
	_, err = f.Write([]byte{0x00, 0x40, 0x01, 0x00, 0x9c, 0x1f}) // chunk header claiming more bytes than follow
	require.NoError(t, err)
	require.NoError(t, f.Close())

	// Append a full page of zeros as well, the other torn-tail shape.
	f, err = os.OpenFile(filepath.Join(walDir, newest), os.O_APPEND|os.O_WRONLY, 0)
	require.NoError(t, err)
	_, err = f.Write(make([]byte, 4096))
	require.NoError(t, err)
	require.NoError(t, f.Close())

	crashVerify(t, dir, testBase+2*3600, 10)
}

// TestStorage_CrashRecovery_AlreadyFlushedSegment ensures rows replayed from a
// segment whose partition is already a complete disk partition are not
// re-inserted (no duplicates) - the situation left behind by the old version.
func TestStorage_CrashRecovery_AlreadyFlushedSegment(t *testing.T) {
	dir := t.TempDir()
	st := crashOpen(t, dir)
	crashIngest(t, st, testBase, testBase+3*3600, 10)
	// Close so the partitions are compacted to disk and the WAL removed, then
	// hand-craft a stale WAL segment containing rows already covered on disk.
	require.NoError(t, st.Close())

	walDir := filepath.Join(dir, walDirName)
	require.NoError(t, os.MkdirAll(walDir, 0o755))
	w, err := newDiskWAL(walDir, 0)
	require.NoError(t, err)
	var stale []Row
	for ts := testBase; ts < testBase+3600; ts += 30 {
		for s := 0; s < 10; s++ {
			stale = append(stale, Row{
				Metric: "http_requests",
				Labels: crashLabels(s),
				DataPoint: DataPoint{
					Timestamp: ts,
					Value:     float64(ts - testBase + int64(s)),
				},
			})
		}
	}
	_, _, err = w.append(operationInsert, stale)
	require.NoError(t, err)
	require.NoError(t, w.flush())

	crashVerify(t, dir, testBase+3*3600, 10)
}

// TestStorage_CrashRecovery_LegacyDirectory opens a directory that contains an
// overlapping disk partition and a WAL segment covering the same range, the
// exact shape produced by the pre-fix version, and expects no duplicates.
func TestStorage_CrashRecovery_LegacyDirectory(t *testing.T) {
	dir := t.TempDir()
	// Build complete disk partitions for the first two hours via a clean close.
	st := crashOpen(t, dir)
	crashIngest(t, st, testBase, testBase+2*3600, 8)
	require.NoError(t, st.Close())

	// Now write a WAL segment that overlaps the on-disk first hour (legacy bug),
	// plus genuinely new rows for the third hour that must be recovered.
	walDir := filepath.Join(dir, walDirName)
	require.NoError(t, os.MkdirAll(walDir, 0o755))
	w, err := newDiskWAL(walDir, 0)
	require.NoError(t, err)
	var rows []Row
	// overlapping (already on disk) rows
	crashIngestIntoWAL := func(from, to int64) {
		for ts := from; ts < to; ts += 30 {
			for s := 0; s < 8; s++ {
				rows = append(rows, Row{
					Metric:    "http_requests",
					Labels:    crashLabels(s),
					DataPoint: DataPoint{Timestamp: ts, Value: float64(ts - testBase + int64(s))},
				})
			}
		}
	}
	crashIngestIntoWAL(testBase, testBase+3600)          // overlap
	crashIngestIntoWAL(testBase+2*3600, testBase+3*3600) // new data
	_, _, err = w.append(operationInsert, rows)
	require.NoError(t, err)
	require.NoError(t, w.flush())

	st2 := crashOpen(t, dir)
	pts, err := st2.Select("http_requests", crashLabels(0), testBase, testBase+4*3600)
	require.NoError(t, err)
	seen := map[int64]int{}
	for _, p := range pts {
		seen[p.Timestamp]++
	}
	for ts, c := range seen {
		assert.Equalf(t, 1, c, "timestamp %d returned %d times", ts, c)
	}
	// The new third-hour rows must be present.
	assert.Equal(t, 1, seen[testBase+2*3600])
	// And the overlapping first-hour rows must appear exactly once.
	assert.Equal(t, 1, seen[testBase])
}

// TestStorage_CrashRecovery_OutOfOrder drives late (out-of-order) writes pushed
// down into an older still-writable partition, so a single WAL segment backs
// more than one memory partition. Repeated crash/reopen rounds must neither
// lose nor duplicate any on-grid point, and segment reclamation must not delete
// a segment still referenced by a surviving memory partition.
func TestStorage_CrashRecovery_OutOfOrder(t *testing.T) {
	dir := t.TempDir()
	const nSeries = 6
	const partitionSec = 3600

	open := func() Storage {
		st, err := NewStorage(
			WithDataPath(dir),
			WithTimestampPrecision(Seconds),
			WithPartitionDuration(time.Hour),
			WithWALBufferedSize(0),
		)
		require.NoError(t, err)
		return st
	}
	write := func(st Storage, ts int64) {
		rows := make([]Row, nSeries)
		for s := range rows {
			rows[s] = Row{Metric: "m", Labels: crashLabels(s),
				DataPoint: DataPoint{Timestamp: ts, Value: float64(ts - testBase + int64(s))}}
		}
		require.NoError(t, st.InsertRows(rows))
	}
	verify := func(upto int64) {
		v := open()
		for s := 0; s < nSeries; s++ {
			pts, err := v.Select("m", crashLabels(s), testBase, upto+partitionSec)
			require.NoError(t, err)
			seen := map[int64]int{}
			for _, p := range pts {
				seen[p.Timestamp]++
			}
			for ts := int64(testBase); ts < upto; ts += 30 {
				require.Equalf(t, 1, seen[ts], "series %d ts %d count=%d", s, ts, seen[ts])
			}
		}
	}

	// Round 1: two hour partitions. Then a late point (off-grid so it is a
	// distinct sample) pushed into the older writable partition.
	st := open()
	for ts := int64(testBase); ts < testBase+2*partitionSec; ts += 30 {
		write(st, ts)
	}
	write(st, testBase+100) // late, lands in the older writable partition
	time.Sleep(80 * time.Millisecond)
	upto := testBase + 2*partitionSec
	verify(upto)

	// Round 2: another hour after a crash-reopen, then crash again.
	st = open()
	for ts := upto; ts < upto+partitionSec; ts += 30 {
		write(st, ts)
	}
	time.Sleep(80 * time.Millisecond)
	upto += partitionSec
	verify(upto)
}
