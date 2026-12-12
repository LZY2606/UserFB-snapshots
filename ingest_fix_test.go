package roaring

// Task-specific regression coverage for the streaming ingest path described in
// the E01137 task:
//   - the Java/C and Go-shifted run-heavy fixtures must read and validate;
//   - a run crossing the 16-bit container end is rejected by Validate;
//   - truncated / over-declared blobs fail without large allocations;
//   - back-to-back records in one stream consume exactly their own bytes.
//
// The allocation budget test mirrors cmd/blobcheck's TotalAlloc measurement and
// the task's 320 KiB aggregate excess rule.

import (
	"bytes"
	"encoding/binary"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"testing"
	"testing/iotest"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func taskIngestPath(name string) string {
	return filepath.Join("testdata", "ingest", name)
}

// taskTotalAlloc runs fn and returns the increase in runtime.MemStats.TotalAlloc.
func taskTotalAlloc(t *testing.T, fn func()) uint64 {
	t.Helper()
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	fn()
	runtime.ReadMemStats(&after)
	if after.TotalAlloc < before.TotalAlloc {
		return 0
	}
	return after.TotalAlloc - before.TotalAlloc
}

func TestTaskIngestFixtures(t *testing.T) {
	t.Run("ok-shifted is the AddOffset(65534) split run", func(t *testing.T) {
		data, err := os.ReadFile(taskIngestPath("ok-shifted.bin"))
		require.NoError(t, err)

		rb := NewBitmap()
		n, err := rb.ReadFrom(bytes.NewReader(data))
		require.NoError(t, err)
		assert.EqualValues(t, len(data), n)
		require.NoError(t, rb.Validate())

		want := []uint32{65534, 65535, 65536, 65537, 65538, 65539, 65540, 65541, 65542, 65543}
		assert.Equal(t, want, rb.ToArray())
		assert.Equal(t, uint32(65543), rb.Maximum())
		assert.True(t, rb.Contains(rb.Maximum()))

		// Every entry point agrees on content and consumed bytes.
		for _, read := range []func(*Bitmap, []byte) (int64, error){
			func(r *Bitmap, d []byte) (int64, error) { return r.FromBuffer(d) },
			func(r *Bitmap, d []byte) (int64, error) { return r.FromUnsafeBytes(d) },
		} {
			other := NewBitmap()
			m, err := read(other, data)
			require.NoError(t, err)
			assert.EqualValues(t, len(data), m)
			assert.Equal(t, want, other.ToArray())
			require.NoError(t, other.Validate())
		}
	})

	t.Run("dense-runs has 20000 legal singleton runs", func(t *testing.T) {
		data, err := os.ReadFile(taskIngestPath("dense-runs.bin"))
		require.NoError(t, err)

		rb := NewBitmap()
		n, err := rb.ReadFrom(bytes.NewReader(data))
		require.NoError(t, err)
		assert.EqualValues(t, len(data), n)
		require.NoError(t, rb.Validate())
		assert.EqualValues(t, 20000, rb.GetCardinality())

		want := make([]uint32, 20000)
		for i := range want {
			want[i] = uint32(7)<<16 | uint32(2*i)
		}
		assert.Equal(t, want, rb.ToArray())
		assert.Equal(t, uint32(498750), rb.Maximum())
		assert.True(t, rb.Contains(rb.Maximum()))
		assert.False(t, rb.Contains(498751))
	})

	t.Run("ok-mixed stays consistent", func(t *testing.T) {
		data, err := os.ReadFile(taskIngestPath("ok-mixed.bin"))
		require.NoError(t, err)
		rb := NewBitmap()
		_, err = rb.ReadFrom(bytes.NewReader(data))
		require.NoError(t, err)
		require.NoError(t, rb.Validate())
		assert.EqualValues(t, 42976, rb.GetCardinality())
		assert.True(t, rb.Contains(rb.Maximum()))
		assert.EqualValues(t, rb.GetCardinality(), uint64(len(rb.ToArray())))
	})

	t.Run("run-wrap crossing the boundary is rejected", func(t *testing.T) {
		data, err := os.ReadFile(taskIngestPath("run-wrap.bin"))
		require.NoError(t, err)
		rb := NewBitmap()
		_, err = rb.ReadFrom(bytes.NewReader(data))
		// Framing reads succeed; validation must refuse the out-of-range run so
		// that Maximum/Contains can never disagree.
		require.NoError(t, err)
		err = rb.Validate()
		assert.ErrorIs(t, err, ErrRunIntervalOutOfRange)
	})

	for _, name := range []string{"cut-header.bin", "cut-runs.bin"} {
		name := name
		t.Run(name+" rejected on stream and file", func(t *testing.T) {
			data, err := os.ReadFile(taskIngestPath(name))
			require.NoError(t, err)

			rb := NewBitmap()
			_, err = rb.ReadFrom(bytes.NewReader(data))
			assert.Error(t, err)
			assert.NotPanics(t, func() { _ = rb.Validate() })

			f, err := os.Open(taskIngestPath(name))
			require.NoError(t, err)
			defer f.Close()
			rbFile := NewBitmap()
			_, err = rbFile.ReadFrom(f)
			assert.Error(t, err)
			assert.NotPanics(t, func() { _ = rbFile.Validate() })
		})
	}
}

func TestTaskBackToBackStreamAccuracy(t *testing.T) {
	okShifted, err := os.ReadFile(taskIngestPath("ok-shifted.bin"))
	require.NoError(t, err)
	denseRuns, err := os.ReadFile(taskIngestPath("dense-runs.bin"))
	require.NoError(t, err)
	okMixed, err := os.ReadFile(taskIngestPath("ok-mixed.bin"))
	require.NoError(t, err)

	extra := BitmapOf(1, 2, 70000)
	extra.AddRange(200000, 300000)
	extraBytes, err := extra.ToBytes()
	require.NoError(t, err)

	records := [][]byte{okShifted, denseRuns, okMixed, extraBytes}
	wantCards := []uint64{10, 20000, 42976, extra.GetCardinality()}

	var stream bytes.Buffer
	for _, rec := range records {
		stream.Write(rec)
	}
	// Repeat the ingest fixtures back to back as well.
	for _, rec := range [][]byte{okShifted, okMixed, okShifted} {
		stream.Write(rec)
		records = append(records, rec)
		wantCards = append(wantCards, 10, 42976, 10)
	}
	full := stream.Bytes()

	for _, readerFactory := range []func([]byte) io.Reader{
		func(d []byte) io.Reader { return bytes.NewReader(d) },
		func(d []byte) io.Reader { return iotest.OneByteReader(bytes.NewReader(d)) },
		func(d []byte) io.Reader { return io.MultiReader(bytes.NewReader(d)) },
	} {
		r := readerFactory(full)
		for i, rec := range records {
			rb := NewBitmap()
			n, err := rb.ReadFrom(r)
			require.NoError(t, err, "record %d", i)
			assert.EqualValuesf(t, len(rec), n, "record %d consumed %d bytes, want %d", i, n, len(rec))
			assert.Equal(t, wantCards[i], rb.GetCardinality(), "record %d", i)
			require.NoError(t, rb.Validate(), "record %d", i)
		}
		// The stream must be fully consumed: no byte of the next record was
		// read away and nothing is left unparsed.
		switch rr := r.(type) {
		case *bytes.Reader:
			assert.Equal(t, 0, rr.Len())
		}
	}

	// Buffer API: FromBuffer slices must advance by exactly each record length.
	rest := full
	for i, rec := range records {
		rb := NewBitmap()
		n, err := rb.FromBuffer(rest)
		require.NoError(t, err, "record %d", i)
		assert.EqualValues(t, len(rec), n)
		assert.Equal(t, wantCards[i], rb.GetCardinality())
		rest = rest[n:]
	}
	assert.Empty(t, rest)
}

// taskBadBatch builds truncated and over-declared blobs of the kinds the
// gateway/object-store path delivers.
func taskBadBatch(t *testing.T) []struct {
	name string
	data []byte
} {
	t.Helper()
	cutHeader, err := os.ReadFile(taskIngestPath("cut-header.bin"))
	require.NoError(t, err)
	cutRuns, err := os.ReadFile(taskIngestPath("cut-runs.bin"))
	require.NoError(t, err)
	dense, err := os.ReadFile(taskIngestPath("dense-runs.bin"))
	require.NoError(t, err)
	mixed, err := os.ReadFile(taskIngestPath("ok-mixed.bin"))
	require.NoError(t, err)

	batch := []struct {
		name string
		data []byte
	}{
		{"cut-header fixture", cutHeader},
		{"cut-runs fixture", cutRuns},
	}

	// no-run cookie claiming 65536 containers, only a handful of bytes present
	bigCount := make([]byte, 8+32)
	binary.LittleEndian.PutUint32(bigCount[0:], serialCookieNoRunContainer)
	binary.LittleEndian.PutUint32(bigCount[4:], 1<<16)
	batch = append(batch, struct {
		name string
		data []byte
	}{"container-count-65536-truncated", bigCount})

	// run cookie, one run container claiming 65535 runs, tiny payload
	bigRuns := []byte{0x3B, 0x30, 0x00, 0x00, // cookie 0x303B, size-1 = 0
		0x01,                   // is-run bitmap: container 0 is a run
		0x00, 0x00, 0x00, 0x00, // key 0, cardinality-1 = 0
		0xFF, 0xFF, // nruns = 65535
	}
	bigRuns = append(bigRuns, make([]byte, 16)...)
	batch = append(batch, struct {
		name string
		data []byte
	}{"run-count-65535-truncated", bigRuns})

	// run cookie claiming 30000 runs with only a few intervals present
	midRuns := []byte{0x3B, 0x30, 0x00, 0x00, 0x01,
		0x01, 0x00, 0x00, 0x75, // key 1, card-1 = 30000
		0x30, 0x75, // nruns = 30000
	}
	midRuns = append(midRuns, []byte{0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00}...)
	batch = append(batch, struct {
		name string
		data []byte
	}{"run-count-30000-truncated", midRuns})

	// Every strict prefix of the dense run-heavy blob: the declared 20000 runs
	// are never all present in a prefix.
	for _, k := range []int{4, 7, 8, 9, 10, 11, 12, 13, 100, 1000, 40000, 70000, 79999} {
		batch = append(batch, struct {
			name string
			data []byte
		}{"dense-prefix-" + taskItoa(k), dense[:k]})
	}
	// Sampled prefixes of the mixed container blob.
	for _, k := range []int{4, 8, 12, 16, 32, 128, 1024, 4096} {
		if k < len(mixed) {
			batch = append(batch, struct {
				name string
				data []byte
			}{"mixed-prefix-" + taskItoa(k), mixed[:k]})
		}
	}
	return batch
}

func taskItoa(n int) string {
	if n == 0 {
		return "0"
	}
	neg := n < 0
	if neg {
		n = -n
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	if neg {
		i--
		buf[i] = '-'
	}
	return string(buf[i:])
}

// TestTaskBadBatchAllocationBudget enforces criterion 3: for the whole bad batch,
// the memory allocated while reading may exceed twice the bytes actually
// received by at most 320 KiB in total.
func TestTaskBadBatchAllocationBudget(t *testing.T) {
	batch := taskBadBatch(t)
	var totalExcess uint64
	for _, tc := range batch {
		data := tc.data
		alloc := taskTotalAlloc(t, func() {
			rb := NewBitmap()
			_, err := rb.ReadFrom(bytes.NewReader(data))
			require.Error(t, err, "%s must be rejected", tc.name)
		})
		received := uint64(len(data))
		var excess uint64
		if alloc > 2*received {
			excess = alloc - 2*received
		}
		t.Logf("%-32s bytes=%-7d alloc=%-8d excess=%d", tc.name, len(data), alloc, excess)
		totalExcess += excess
	}
	t.Logf("total excess over 2x received: %d bytes (budget 327680)", totalExcess)
	assert.LessOrEqual(t, totalExcess, uint64(320*1024),
		"bad-batch allocation excess exceeds 320 KiB")
}

// BenchmarkTaskDenseRunsReadValidate measures read + Validate for a legal
// container with 20000 runs (the regression for the quadratic validator).
func BenchmarkTaskDenseRunsReadValidate(b *testing.B) {
	data, err := os.ReadFile(taskIngestPath("dense-runs.bin"))
	require.NoError(b, err)
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		rb := NewBitmap()
		if _, err := rb.ReadFrom(bytes.NewReader(data)); err != nil {
			b.Fatal(err)
		}
		if err := rb.Validate(); err != nil {
			b.Fatal(err)
		}
	}
}

// BenchmarkTaskOkMixedReadValidate is the normal mixed-stream allocation
// reference (criterion 5).
func BenchmarkTaskOkMixedReadValidate(b *testing.B) {
	data, err := os.ReadFile(taskIngestPath("ok-mixed.bin"))
	require.NoError(b, err)
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		rb := NewBitmap()
		if _, err := rb.ReadFrom(bytes.NewReader(data)); err != nil {
			b.Fatal(err)
		}
		if err := rb.Validate(); err != nil {
			b.Fatal(err)
		}
	}
}
