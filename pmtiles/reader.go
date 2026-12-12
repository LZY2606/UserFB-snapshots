package pmtiles

import (
	"context"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// objectSizer is implemented by buckets that can report the total size of an
// object. It is an optional extension of the Bucket interface.
type objectSizer interface {
	Size(ctx context.Context, key string) (int64, error)
}

// archiveSize returns the total size of the object behind key. Every bucket
// implementation in this package supports the lookup.
func archiveSize(ctx context.Context, bucket Bucket, key string) (int64, error) {
	sizer, ok := bucket.(objectSizer)
	if !ok {
		return 0, fmt.Errorf("bucket %T cannot determine archive size", bucket)
	}
	return sizer.Size(ctx, key)
}

// readRangeStrict fetches the half-open range [offset, offset+length) and
// requires exactly length bytes. A truncated or otherwise short response is
// reported as an error instead of being silently treated as complete data, so
// a cut-off download can never yield partial directory or tile bytes.
func readRangeStrict(ctx context.Context, bucket Bucket, key string, offset, length int64) ([]byte, error) {
	if offset < 0 {
		return nil, fmt.Errorf("invalid range offset %d", offset)
	}
	if length < 0 {
		return nil, fmt.Errorf("invalid range length %d", length)
	}
	if length == 0 {
		return []byte{}, nil
	}
	r, err := bucket.NewRangeReader(ctx, key, offset, length)
	if err != nil {
		return nil, err
	}
	defer r.Close()
	b, err := io.ReadAll(r)
	if err != nil {
		return nil, err
	}
	if int64(len(b)) != length {
		return nil, fmt.Errorf("short read at offset %d: expected %d bytes but got %d; the archive is truncated or corrupted", offset, length, len(b))
	}
	return b, nil
}

// Size reports the size of a local archive by statting the file.
func (b FileBucket) Size(_ context.Context, key string) (int64, error) {
	info, err := os.Stat(filepath.Join(b.path, key))
	if err != nil {
		return 0, err
	}
	return info.Size(), nil
}

// Size reports the size of a remote archive. A HEAD request is used first;
// servers that do not support HEAD fall back to a one-byte ranged GET whose
// Content-Range header carries the total object length.
func (b HTTPBucket) Size(ctx context.Context, key string) (int64, error) {
	reqURL := b.baseURL + "/" + key

	headReq, err := http.NewRequestWithContext(ctx, http.MethodHead, reqURL, nil)
	if err != nil {
		return 0, err
	}
	resp, err := b.client.Do(headReq)
	if err != nil {
		return 0, err
	}
	resp.Body.Close()
	if resp.StatusCode == http.StatusOK && resp.ContentLength >= 0 {
		return resp.ContentLength, nil
	}

	getReq, err := http.NewRequestWithContext(ctx, http.MethodGet, reqURL, nil)
	if err != nil {
		return 0, err
	}
	getReq.Header.Set("Range", "bytes=0-0")
	resp, err = b.client.Do(getReq)
	if err != nil {
		return 0, err
	}
	defer resp.Body.Close()
	if resp.StatusCode == http.StatusOK {
		// Server ignored the Range header; Content-Length is the whole object.
		if resp.ContentLength >= 0 {
			return resp.ContentLength, nil
		}
		return 0, fmt.Errorf("could not determine archive size: no Content-Length")
	}
	if resp.StatusCode != http.StatusPartialContent {
		return 0, fmt.Errorf("HTTP error: %d", resp.StatusCode)
	}
	total, err := parseContentRangeTotal(resp.Header.Get("Content-Range"))
	if err != nil {
		return 0, err
	}
	return total, nil
}

// parseContentRangeTotal extracts the total size from a Content-Range header
// of the form "bytes 0-0/12345".
func parseContentRangeTotal(contentRange string) (int64, error) {
	idx := strings.LastIndex(contentRange, "/")
	if idx < 0 {
		return 0, fmt.Errorf("missing Content-Range header")
	}
	total := contentRange[idx+1:]
	if total == "*" {
		return 0, fmt.Errorf("server did not report total archive size")
	}
	n, err := strconv.ParseInt(total, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("invalid Content-Range header %q", contentRange)
	}
	return n, nil
}

// Size reports the size of an object behind a gocloud bucket.
func (ba BucketAdapter) Size(ctx context.Context, key string) (int64, error) {
	attrs, err := ba.Bucket.Attributes(ctx, key)
	if err != nil {
		return 0, err
	}
	return attrs.Size, nil
}

// Size reports the size of an object held by the in-memory test bucket.
func (m *mockBucket) Size(_ context.Context, key string) (int64, error) {
	bs, ok := m.items[key]
	if !ok {
		return 0, os.ErrNotExist
	}
	return int64(len(bs)), nil
}
