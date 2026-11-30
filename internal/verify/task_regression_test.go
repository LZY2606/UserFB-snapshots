package verify

import (
	"bytes"
	"compress/gzip"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"io"
	"strings"
	"testing"

	v1 "github.com/google/go-containerregistry/pkg/v1"
	"github.com/google/go-containerregistry/pkg/v1/types"

	"github.com/google/go-containerregistry/task_support/taskcheck"
)

func taskSHA256(t *testing.T, data []byte) v1.Hash {
	t.Helper()
	sum := sha256.Sum256(data)
	return v1.Hash{Algorithm: "sha256", Hex: hex.EncodeToString(sum[:])}
}

func taskGzip(t *testing.T, data []byte, level int) []byte {
	t.Helper()
	var buf bytes.Buffer
	w, err := gzip.NewWriterLevel(&buf, level)
	if err != nil {
		t.Fatalf("gzip.NewWriterLevel(%d): %v", level, err)
	}
	if _, err := w.Write(data); err != nil {
		t.Fatalf("gzip write: %v", err)
	}
	if err := w.Close(); err != nil {
		t.Fatalf("gzip close: %v", err)
	}
	return buf.Bytes()
}

func taskRoot(diffIDs ...v1.Hash) string {
	if len(diffIDs) == 0 {
		return ""
	}
	fp := diffIDs[0].String()
	for _, d := range diffIDs[1:] {
		sum := sha256.Sum256([]byte(fp + " " + d.String()))
		fp = "sha256:" + hex.EncodeToString(sum[:])
	}
	return fp
}

// taskSource tracks how often each local layer was opened and whether every
// opened source was closed.
type taskSource struct {
	t      *testing.T
	data   map[v1.Hash][]byte
	opens  map[v1.Hash]int
	opened int
	closed int
}

func newTaskSource(t *testing.T, data map[v1.Hash][]byte) *taskSource {
	return &taskSource{t: t, data: data, opens: map[v1.Hash]int{}}
}

func (s *taskSource) open(h v1.Hash) (io.ReadCloser, error) {
	s.opens[h]++
	s.opened++
	data, ok := s.data[h]
	if !ok {
		return nil, fmt.Errorf("no local source for %s", h)
	}
	return &taskTrackedReader{
		Reader: bytes.NewReader(data),
		onClose: func() {
			s.closed++
		},
	}, nil
}

type taskTrackedReader struct {
	*bytes.Reader
	onClose func()
}

func (r *taskTrackedReader) Close() error {
	r.onClose()
	return nil
}

func taskDescriptor(mediaType types.MediaType, encoded []byte) (v1.Descriptor, v1.Hash) {
	h := v1.Hash{Algorithm: "sha256", Hex: hex.EncodeToString(func() []byte {
		sum := sha256.Sum256(encoded)
		return sum[:]
	}())}
	return v1.Descriptor{MediaType: mediaType, Size: int64(len(encoded)), Digest: h}, h
}

func taskRequireNoEvidence(c *taskcheck.C, report LayerSequenceReport, tag string) {
	c.Check(len(report.Layers) == 0, "%s: error exposed partial layer evidence: %+v", tag, report.Layers)
	c.Check(report.RootFingerprint == "", "%s: error exposed a root fingerprint: %q", tag, report.RootFingerprint)
}

func TestTaskRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		t.Run("uncompressed_and_gzip_evidence", func(t *testing.T) {
			rawA := []byte("first plain layer\n")
			rawB := []byte(strings.Repeat("second gzip layer; ", 8))
			gzB := taskGzip(t, rawB, gzip.BestSpeed)

			dA, _ := taskDescriptor(types.OCIUncompressedLayer, rawA)
			dB, _ := taskDescriptor(types.OCILayer, gzB)
			diffA := taskSHA256(t, rawA)
			diffB := taskSHA256(t, rawB)

			src := newTaskSource(t, map[v1.Hash][]byte{dA.Digest: rawA, dB.Digest: gzB})
			report, err := VerifyLayerSequence([]v1.Descriptor{dA, dB}, []v1.Hash{diffA, diffB}, src.open, -1, -1)
			if err != nil {
				t.Fatalf("VerifyLayerSequence: %v", err)
			}
			c.Check(len(report.Layers) == 2, "expected 2 evidence records, got %d", len(report.Layers))
			if len(report.Layers) == 2 {
				c.Check(report.Layers[0].EncodedDigest == dA.Digest, "layer 1 encoded digest = %v", report.Layers[0].EncodedDigest)
				c.Check(report.Layers[0].DiffID == diffA, "layer 1 diff id = %v", report.Layers[0].DiffID)
				c.Check(report.Layers[0].EncodedBytes == int64(len(rawA)) && report.Layers[0].DecodedBytes == int64(len(rawA)), "layer 1 byte counts = %d/%d", report.Layers[0].EncodedBytes, report.Layers[0].DecodedBytes)
				c.Check(report.Layers[1].EncodedDigest == dB.Digest, "layer 2 encoded digest = %v", report.Layers[1].EncodedDigest)
				c.Check(report.Layers[1].DiffID == diffB, "layer 2 diff id = %v", report.Layers[1].DiffID)
				c.Check(report.Layers[1].EncodedBytes == int64(len(gzB)) && report.Layers[1].DecodedBytes == int64(len(rawB)), "layer 2 byte counts = %d/%d", report.Layers[1].EncodedBytes, report.Layers[1].DecodedBytes)
			}
			c.Check(report.RootFingerprint == taskRoot(diffA, diffB), "root fingerprint = %q, want %q", report.RootFingerprint, taskRoot(diffA, diffB))
			c.Check(src.opened == 2 && src.closed == 2, "opened/closed = %d/%d", src.opened, src.closed)
		})

		t.Run("equivalent_recompression_shares_root", func(t *testing.T) {
			raw := []byte(strings.Repeat("equivalent re-encoded layer payload; ", 40))
			gzFast := taskGzip(t, raw, gzip.BestSpeed)
			gzBest := taskGzip(t, raw, gzip.BestCompression)
			if bytes.Equal(gzFast, gzBest) {
				t.Fatal("fixture: compression levels produced identical bytes")
			}
			dFast, _ := taskDescriptor(types.OCILayer, gzFast)
			dBest, _ := taskDescriptor(types.OCILayer, gzBest)
			c.Check(dFast.Digest != dBest.Digest, "fixture: encoded digests unexpectedly equal")
			diff := taskSHA256(t, raw)

			srcA := newTaskSource(t, map[v1.Hash][]byte{dFast.Digest: gzFast})
			reportA, err := VerifyLayerSequence([]v1.Descriptor{dFast}, []v1.Hash{diff}, srcA.open, -1, -1)
			if err != nil {
				t.Fatalf("fast recompression: %v", err)
			}
			srcB := newTaskSource(t, map[v1.Hash][]byte{dBest.Digest: gzBest})
			reportB, err := VerifyLayerSequence([]v1.Descriptor{dBest}, []v1.Hash{diff}, srcB.open, -1, -1)
			if err != nil {
				t.Fatalf("best recompression: %v", err)
			}
			c.Check(reportA.RootFingerprint == reportB.RootFingerprint, "equivalent layers disagree: %q vs %q", reportA.RootFingerprint, reportB.RootFingerprint)
			c.Check(reportA.RootFingerprint == diff.String(), "single-layer root = %q, want diff id %q", reportA.RootFingerprint, diff.String())
			c.Check(reportA.Layers[0].EncodedBytes != reportB.Layers[0].EncodedBytes, "fixture: encoded byte counts should differ")
			c.Check(reportA.Layers[0].DecodedBytes == reportB.Layers[0].DecodedBytes, "decoded byte counts differ: %d vs %d", reportA.Layers[0].DecodedBytes, reportB.Layers[0].DecodedBytes)
		})

		t.Run("repeated_encoded_digest_opens_once", func(t *testing.T) {
			raw := []byte("repeated layer bytes")
			encoded := taskGzip(t, raw, gzip.BestSpeed)
			d, _ := taskDescriptor(types.OCILayer, encoded)
			diff := taskSHA256(t, raw)

			src := newTaskSource(t, map[v1.Hash][]byte{d.Digest: encoded})
			report, err := VerifyLayerSequence([]v1.Descriptor{d, d, d}, []v1.Hash{diff, diff, diff}, src.open, int64(len(raw)), int64(3*len(raw)))
			if err != nil {
				t.Fatalf("VerifyLayerSequence: %v", err)
			}
			c.Check(src.opens[d.Digest] == 1, "local source opened %d times for one encoded digest", src.opens[d.Digest])
			c.Check(src.opened == 1 && src.closed == 1, "opened/closed = %d/%d", src.opened, src.closed)
			c.Check(len(report.Layers) == 3, "evidence count = %d", len(report.Layers))
			for i, ev := range report.Layers {
				c.Check(ev.EncodedDigest == d.Digest && ev.DiffID == diff, "layer %d identities = %v/%v", i+1, ev.EncodedDigest, ev.DiffID)
				c.Check(ev.DecodedBytes == int64(len(raw)), "layer %d decoded bytes = %d", i+1, ev.DecodedBytes)
			}
			// The same diff id repeated three times must still chain forward.
			c.Check(report.RootFingerprint == taskRoot(diff, diff, diff), "root fingerprint = %q", report.RootFingerprint)
		})

		t.Run("repeated_digest_each_occurrence_checked", func(t *testing.T) {
			raw := []byte("one encoded layer, two expectations")
			encoded := taskGzip(t, raw, gzip.BestSpeed)
			d, _ := taskDescriptor(types.OCILayer, encoded)
			diff := taskSHA256(t, raw)
			other := taskSHA256(t, []byte("a different expectation"))
			src := newTaskSource(t, map[v1.Hash][]byte{d.Digest: encoded})
			report, err := VerifyLayerSequence([]v1.Descriptor{d, d}, []v1.Hash{diff, other}, src.open, -1, -1)
			c.Check(err != nil, "mismatched second expectation accepted")
			c.Check(err != nil && strings.Contains(err.Error(), "layer 2"), "error should name layer 2: %v", err)
			taskRequireNoEvidence(c, report, "repeated digest mismatch")
			c.Check(src.opened == 1 && src.closed == 1, "opened/closed = %d/%d", src.opened, src.closed)
		})

		t.Run("decoded_budget_boundaries", func(t *testing.T) {
			rawA := []byte(strings.Repeat("a", 100))
			rawB := []byte(strings.Repeat("b", 50))
			gzA := taskGzip(t, rawA, gzip.BestSpeed)
			dA, _ := taskDescriptor(types.OCILayer, gzA)
			dB, _ := taskDescriptor(types.OCIUncompressedLayer, rawB)
			diffA, diffB := taskSHA256(t, rawA), taskSHA256(t, rawB)
			data := map[v1.Hash][]byte{dA.Digest: gzA, dB.Digest: rawB}

			// Exactly reaching the per-layer limit and the total limit passes.
			src := newTaskSource(t, data)
			report, err := VerifyLayerSequence([]v1.Descriptor{dA, dB}, []v1.Hash{diffA, diffB}, src.open, 100, 150)
			c.Check(err == nil, "budget reached exactly rejected: %v", err)
			c.Check(len(report.Layers) == 2, "evidence count = %d", len(report.Layers))

			// One byte under the per-layer limit fails.
			src = newTaskSource(t, data)
			report, err = VerifyLayerSequence([]v1.Descriptor{dA, dB}, []v1.Hash{diffA, diffB}, src.open, 99, -1)
			c.Check(err != nil, "per-layer budget exceeded accepted")
			c.Check(err != nil && strings.Contains(err.Error(), "layer 1"), "error should name layer 1: %v", err)
			taskRequireNoEvidence(c, report, "per-layer budget")
			c.Check(src.opened == 1 && src.closed == 1, "per-layer budget opened/closed = %d/%d", src.opened, src.closed)

			// One byte under the total limit fails.
			src = newTaskSource(t, data)
			report, err = VerifyLayerSequence([]v1.Descriptor{dA, dB}, []v1.Hash{diffA, diffB}, src.open, -1, 149)
			c.Check(err != nil, "total budget exceeded accepted")
			c.Check(err != nil && strings.Contains(err.Error(), "layer 2"), "error should name layer 2: %v", err)
			taskRequireNoEvidence(c, report, "total budget")
			c.Check(src.opened == 2 && src.closed == 2, "total budget opened/closed = %d/%d", src.opened, src.closed)

			// A repeated layer counts toward the total once per occurrence.
			src = newTaskSource(t, map[v1.Hash][]byte{dA.Digest: gzA})
			report, err = VerifyLayerSequence([]v1.Descriptor{dA, dA}, []v1.Hash{diffA, diffA}, src.open, 100, 200)
			c.Check(err == nil, "repeated layer total budget exactly reached rejected: %v", err)
			c.Check(len(report.Layers) == 2, "repeated evidence count = %d", len(report.Layers))

			src = newTaskSource(t, map[v1.Hash][]byte{dA.Digest: gzA})
			report, err = VerifyLayerSequence([]v1.Descriptor{dA, dA}, []v1.Hash{diffA, diffA}, src.open, 100, 199)
			c.Check(err != nil, "repeated layer total budget overflow accepted")
			taskRequireNoEvidence(c, report, "repeated total budget")
			c.Check(src.opened == 1 && src.closed == 1, "repeated total budget opened/closed = %d/%d", src.opened, src.closed)
		})

		t.Run("incomplete_and_malformed_reads", func(t *testing.T) {
			raw := []byte("layer payload for malformed reads")
			diff := taskSHA256(t, raw)
			encoded := taskGzip(t, raw, gzip.BestSpeed)
			goodDesc, _ := taskDescriptor(types.OCILayer, encoded)

			// Declared size larger than the bytes actually available.
			short := v1.Descriptor{MediaType: types.OCIUncompressedLayer, Size: int64(len(raw) + 5), Digest: taskSHA256(t, raw)}
			src := newTaskSource(t, map[v1.Hash][]byte{short.Digest: raw})
			report, err := VerifyLayerSequence([]v1.Descriptor{short}, []v1.Hash{diff}, src.open, -1, -1)
			c.Check(err != nil, "short source accepted")
			taskRequireNoEvidence(c, report, "short source")
			c.Check(src.opened == 1 && src.closed == 1, "short source opened/closed = %d/%d", src.opened, src.closed)

			// Declared size smaller than the byte stream (trailing input).
			long := []byte(strings.Repeat("trailing", 4))
			longDesc := v1.Descriptor{MediaType: types.OCIUncompressedLayer, Size: int64(len(long) - 1), Digest: taskSHA256(t, long[:len(long)-1])}
			src = newTaskSource(t, map[v1.Hash][]byte{longDesc.Digest: long})
			report, err = VerifyLayerSequence([]v1.Descriptor{longDesc}, []v1.Hash{taskSHA256(t, long[:len(long)-1])}, src.open, -1, -1)
			c.Check(err != nil, "trailing input accepted")
			taskRequireNoEvidence(c, report, "trailing input")

			// Declared digest does not match the bytes.
			wrongDigest := taskSHA256(t, []byte("not the actual layer"))
			d := v1.Descriptor{MediaType: types.OCIUncompressedLayer, Size: int64(len(raw)), Digest: wrongDigest}
			src = newTaskSource(t, map[v1.Hash][]byte{wrongDigest: raw})
			report, err = VerifyLayerSequence([]v1.Descriptor{d}, []v1.Hash{diff}, src.open, -1, -1)
			c.Check(err != nil, "wrong encoded digest accepted")
			taskRequireNoEvidence(c, report, "wrong encoded digest")

			// Truncated gzip: the exact encoded bytes are supplied but the
			// gzip stream has no valid trailer.
			truncated := encoded[:len(encoded)-4]
			truncDesc, _ := taskDescriptor(types.OCILayer, truncated)
			src = newTaskSource(t, map[v1.Hash][]byte{truncDesc.Digest: truncated})
			report, err = VerifyLayerSequence([]v1.Descriptor{truncDesc}, []v1.Hash{diff}, src.open, -1, -1)
			c.Check(err != nil, "truncated gzip accepted")
			taskRequireNoEvidence(c, report, "truncated gzip")
			c.Check(src.opened == 1 && src.closed == 1, "truncated gzip opened/closed = %d/%d", src.opened, src.closed)

			// Corrupted gzip checksum trailer.
			corrupt := append([]byte(nil), encoded...)
			corrupt[len(corrupt)-6] ^= 0xff
			corruptDesc, _ := taskDescriptor(types.OCILayer, corrupt)
			src = newTaskSource(t, map[v1.Hash][]byte{corruptDesc.Digest: corrupt})
			report, err = VerifyLayerSequence([]v1.Descriptor{corruptDesc}, []v1.Hash{diff}, src.open, -1, -1)
			c.Check(err != nil, "corrupt gzip trailer accepted")
			taskRequireNoEvidence(c, report, "corrupt gzip trailer")

			// gzip bytes declared as an uncompressed layer must not be
			// transparently decompressed.
			rawGzipDesc, _ := taskDescriptor(types.OCIUncompressedLayer, encoded)
			src = newTaskSource(t, map[v1.Hash][]byte{rawGzipDesc.Digest: encoded})
			report, err = VerifyLayerSequence([]v1.Descriptor{rawGzipDesc}, []v1.Hash{diff}, src.open, -1, -1)
			c.Check(err != nil, "gzip bytes declared uncompressed were decompressed anyway")
			taskRequireNoEvidence(c, report, "gzip declared uncompressed")

			// Unsupported layer encoding is reported rather than probed.
			zstd := v1.Descriptor{MediaType: types.OCILayerZStd, Size: int64(len(encoded)), Digest: goodDesc.Digest}
			src = newTaskSource(t, map[v1.Hash][]byte{goodDesc.Digest: encoded})
			report, err = VerifyLayerSequence([]v1.Descriptor{zstd}, []v1.Hash{diff}, src.open, -1, -1)
			c.Check(err != nil, "unsupported media type accepted")
			c.Check(err != nil && strings.Contains(err.Error(), "unsupported layer media type"), "error should mention unsupported format: %v", err)
			taskRequireNoEvidence(c, report, "unsupported media type")
			c.Check(src.opened == 0, "unsupported media type opened %d sources", src.opened)
		})

		t.Run("table_and_metadata_validation", func(t *testing.T) {
			raw := []byte("metadata validation layer")
			encoded := taskGzip(t, raw, gzip.BestSpeed)
			d, _ := taskDescriptor(types.OCILayer, encoded)
			diff := taskSHA256(t, raw)
			src := newTaskSource(t, map[v1.Hash][]byte{d.Digest: encoded})

			report, err := VerifyLayerSequence([]v1.Descriptor{d}, []v1.Hash{diff, diff}, src.open, -1, -1)
			c.Check(err != nil, "table length mismatch accepted")
			taskRequireNoEvidence(c, report, "table length mismatch")
			c.Check(src.opened == 0, "table length mismatch opened %d sources", src.opened)

			// Same encoded digest, contradictory sizes.
			sizeConflict := d
			sizeConflict.Size++
			report, err = VerifyLayerSequence([]v1.Descriptor{d, sizeConflict}, []v1.Hash{diff, diff}, src.open, -1, -1)
			c.Check(err != nil, "conflicting sizes accepted")
			c.Check(err != nil && strings.Contains(err.Error(), "layer 2"), "error should name layer 2: %v", err)
			taskRequireNoEvidence(c, report, "conflicting sizes")
			c.Check(src.opened == 0, "conflicting sizes opened %d sources", src.opened)

			// Same encoded digest, contradictory media types.
			mediaConflict := d
			mediaConflict.MediaType = types.OCIUncompressedLayer
			report, err = VerifyLayerSequence([]v1.Descriptor{d, mediaConflict}, []v1.Hash{diff, diff}, src.open, -1, -1)
			c.Check(err != nil, "conflicting media types accepted")
			c.Check(err != nil && strings.Contains(err.Error(), "layer 2"), "error should name layer 2: %v", err)
			taskRequireNoEvidence(c, report, "conflicting media types")
			c.Check(src.opened == 0, "conflicting media types opened %d sources", src.opened)

			// Malformed digests are reported with a layer number.
			badDigest := d
			badDigest.Digest = v1.Hash{Algorithm: "sha256", Hex: "not-hex"}
			report, err = VerifyLayerSequence([]v1.Descriptor{badDigest}, []v1.Hash{diff}, src.open, -1, -1)
			c.Check(err != nil, "malformed descriptor digest accepted")
			taskRequireNoEvidence(c, report, "malformed descriptor digest")

			badDiff := v1.Hash{Algorithm: "sha256", Hex: "short"}
			report, err = VerifyLayerSequence([]v1.Descriptor{d}, []v1.Hash{badDiff}, src.open, -1, -1)
			c.Check(err != nil, "malformed diff id accepted")
			taskRequireNoEvidence(c, report, "malformed diff id")
		})

		t.Run("empty_chain_has_no_root", func(t *testing.T) {
			src := newTaskSource(t, nil)
			report, err := VerifyLayerSequence(nil, nil, src.open, 0, 0)
			c.Check(err == nil, "empty chain rejected: %v", err)
			c.Check(len(report.Layers) == 0, "empty chain evidence = %+v", report.Layers)
			c.Check(report.RootFingerprint == "", "empty chain root fingerprint = %q", report.RootFingerprint)
			c.Check(src.opened == 0, "empty chain opened %d sources", src.opened)
		})

		t.Run("open_failure_closes_nothing_extra", func(t *testing.T) {
			raw := []byte("open failure layer")
			diff := taskSHA256(t, raw)
			d := v1.Descriptor{MediaType: types.OCIUncompressedLayer, Size: int64(len(raw)), Digest: taskSHA256(t, raw)}
			src := newTaskSource(t, nil) // no local source configured
			report, err := VerifyLayerSequence([]v1.Descriptor{d}, []v1.Hash{diff}, src.open, -1, -1)
			c.Check(err != nil, "missing local source accepted")
			c.Check(err != nil && strings.Contains(err.Error(), "open local layer"), "open failure should be reported: %v", err)
			taskRequireNoEvidence(c, report, "open failure")
		})
	})
}
