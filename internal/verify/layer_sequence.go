// Copyright 2024 Google LLC All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//    http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package verify

import (
	"compress/gzip"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"hash"
	"io"

	v1 "github.com/google/go-containerregistry/pkg/v1"
	"github.com/google/go-containerregistry/pkg/v1/types"
)

// LayerEvidence records the identities of one layer in a verified root
// filesystem sequence.
type LayerEvidence struct {
	// EncodedDigest is the digest of the bytes as stored in the manifest.
	EncodedDigest v1.Hash
	// DiffID is the digest of the uncompressed layer bytes.
	DiffID v1.Hash
	// EncodedBytes is the number of encoded bytes read from the local source.
	EncodedBytes int64
	// DecodedBytes is the number of uncompressed bytes produced by the layer.
	DecodedBytes int64
}

// LayerSequenceReport is the result of verifying that an ordered list of layer
// descriptors matches an ordered list of rootfs.diff_ids.
type LayerSequenceReport struct {
	// Layers holds one evidence record per manifest layer, in manifest order.
	Layers []LayerEvidence
	// RootFingerprint is the chained root filesystem fingerprint. It is empty
	// for an empty layer chain.
	RootFingerprint string
}

// VerifyLayerSequence verifies that the layer descriptors from an OCI manifest
// describe the root filesystem promised by a configuration's rootfs.diff_ids.
//
// The encoded bytes for each layer are read through open exactly once per
// distinct encoded digest, even when the same digest appears several times in
// the chain. Encoded bytes must match the descriptor's Size and Digest, and the
// uncompressed bytes must match the corresponding rootfs.diff_id. Only OCI
// uncompressed and gzip layers are understood; any other media type is
// reported as an error rather than being probed for gzip magic.
//
// perLayerLimit and totalLimit bound the number of uncompressed bytes allowed
// for any one layer occurrence and for all occurrences combined. Reaching a
// limit exactly is permitted; a negative limit disables it.
//
// On error no partial evidence is returned.
func VerifyLayerSequence(descriptors []v1.Descriptor, diffIDs []v1.Hash, open func(v1.Hash) (io.ReadCloser, error), perLayerLimit, totalLimit int64) (LayerSequenceReport, error) {
	if open == nil {
		return LayerSequenceReport{}, errors.New("verify layer sequence: nil layer opener")
	}
	if len(descriptors) != len(diffIDs) {
		return LayerSequenceReport{}, fmt.Errorf("verify layer sequence: manifest has %d layer descriptors but configuration has %d rootfs.diff_ids", len(descriptors), len(diffIDs))
	}

	// Validate the whole table before opening any local source so that a
	// problem late in the chain cannot produce partial side effects.
	compressedByDigest := make(map[string]bool, len(descriptors))
	mediaByDigest := make(map[string]types.MediaType, len(descriptors))
	sizeByDigest := make(map[string]int64, len(descriptors))
	for i := range descriptors {
		d := descriptors[i]
		layerNo := i + 1
		if err := validateLayerHash(d.Digest); err != nil {
			return LayerSequenceReport{}, fmt.Errorf("layer %d: invalid descriptor digest %q: %w", layerNo, d.Digest, err)
		}
		if err := validateLayerHash(diffIDs[i]); err != nil {
			return LayerSequenceReport{}, fmt.Errorf("layer %d: invalid rootfs.diff_id %q: %w", layerNo, diffIDs[i], err)
		}
		if d.Size < 0 {
			return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): invalid negative descriptor size %d", layerNo, d.Digest, d.Size)
		}
		compressed, err := layerEncoding(d.MediaType)
		if err != nil {
			return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): %w", layerNo, d.Digest, err)
		}

		key := d.Digest.String()
		if prevSize, ok := sizeByDigest[key]; ok {
			if prevSize != d.Size {
				return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): conflicting descriptor metadata for repeated encoded digest %s: size %d differs from size %d", layerNo, d.Digest, key, d.Size, prevSize)
			}
			if prevMedia := mediaByDigest[key]; prevMedia != d.MediaType {
				return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): conflicting descriptor metadata for repeated encoded digest %s: media type %q differs from %q", layerNo, d.Digest, key, d.MediaType, prevMedia)
			}
			if compressedByDigest[key] != compressed {
				return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): conflicting descriptor metadata for repeated encoded digest %s: encoding differs", layerNo, d.Digest, key)
			}
			continue
		}
		sizeByDigest[key] = d.Size
		mediaByDigest[key] = d.MediaType
		compressedByDigest[key] = compressed
	}

	cache := make(map[string]layerResult, len(descriptors))
	evidence := make([]LayerEvidence, 0, len(descriptors))
	var totalDecoded int64

	for i := range descriptors {
		d := descriptors[i]
		layerNo := i + 1
		key := d.Digest.String()

		res, ok := cache[key]
		if !ok {
			rc, err := open(d.Digest)
			if err != nil {
				return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): open local layer: %w", layerNo, d.Digest, err)
			}
			res, err = readLayer(rc, d, compressedByDigest[key])
			closeErr := rc.Close()
			if err != nil {
				return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): %w", layerNo, d.Digest, err)
			}
			if closeErr != nil {
				return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): close local layer: %w", layerNo, d.Digest, closeErr)
			}
			cache[key] = res
		}

		// Every occurrence, including repeats of the same encoded digest,
		// must agree with its own expected diff_id.
		if res.diffID != diffIDs[i] {
			return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): rootfs.diff_id mismatch: computed %s, expected %s", layerNo, d.Digest, res.diffID, diffIDs[i])
		}
		if perLayerLimit >= 0 && res.decoded > perLayerLimit {
			return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): decoded size %d exceeds per-layer limit %d", layerNo, d.Digest, res.decoded, perLayerLimit)
		}
		totalDecoded += res.decoded
		if totalLimit >= 0 && totalDecoded > totalLimit {
			return LayerSequenceReport{}, fmt.Errorf("layer %d (%s): cumulative decoded size %d exceeds total limit %d", layerNo, d.Digest, totalDecoded, totalLimit)
		}

		evidence = append(evidence, LayerEvidence{
			EncodedDigest: d.Digest,
			DiffID:        res.diffID,
			EncodedBytes:  res.encoded,
			DecodedBytes:  res.decoded,
		})
	}

	return LayerSequenceReport{
		Layers:          evidence,
		RootFingerprint: rootFingerprint(evidence),
	}, nil
}

// layerResult is the outcome of reading one distinct encoded layer once.
type layerResult struct {
	diffID  v1.Hash
	encoded int64
	decoded int64
}

// layerEncoding reports whether the media type is a gzip-encoded layer.
// Formats are identified by declared media type only; bytes are never sniffed.
func layerEncoding(mt types.MediaType) (compressed bool, err error) {
	switch mt {
	case types.OCIUncompressedLayer:
		return false, nil
	case types.OCILayer:
		return true, nil
	default:
		return false, fmt.Errorf("unsupported layer media type %q", mt)
	}
}

func validateLayerHash(h v1.Hash) error {
	_, err := v1.NewHash(h.String())
	return err
}

// rootFingerprint chains diff_ids in order: the first layer is represented by
// its own diff_id, and every later step hashes the previous fingerprint string,
// a space, and the layer's diff_id string.
func rootFingerprint(layers []LayerEvidence) string {
	if len(layers) == 0 {
		return ""
	}
	fp := layers[0].DiffID.String()
	for _, l := range layers[1:] {
		sum := sha256.Sum256([]byte(fp + " " + l.DiffID.String()))
		fp = "sha256:" + hex.EncodeToString(sum[:])
	}
	return fp
}

func readLayer(r io.Reader, d v1.Descriptor, compressed bool) (layerResult, error) {
	encodedHasher, err := v1.Hasher(d.Digest.Algorithm)
	if err != nil {
		return layerResult{}, err
	}
	// The uncompressed bytes are always measured with SHA-256, regardless of
	// the algorithm used for the encoded descriptor digest.
	decodedHasher := sha256.New()

	encoded := &exactReader{
		r:         r,
		remaining: d.Size,
		hasher:    encodedHasher,
	}

	var (
		decoded   int64
		decodeErr error
	)
	if compressed {
		gz, err := gzip.NewReader(encoded)
		if err != nil {
			return layerResult{}, fmt.Errorf("invalid gzip layer: %w", err)
		}
		decoded, decodeErr = io.Copy(decodedHasher, gz)
		if err := gz.Close(); decodeErr == nil && err != nil {
			decodeErr = fmt.Errorf("close gzip layer: %w", err)
		}
	} else {
		decoded, decodeErr = io.Copy(decodedHasher, encoded)
	}

	// The encoded stream must contain exactly the declared number of bytes.
	if encoded.read != d.Size {
		if decodeErr != nil {
			return layerResult{}, fmt.Errorf("encoded layer is shorter than declared size: read %d of %d bytes: %v", encoded.read, d.Size, decodeErr)
		}
		return layerResult{}, fmt.Errorf("encoded layer size mismatch: read %d bytes, descriptor declares %d", encoded.read, d.Size)
	}
	// Reading exactly the declared size must land on the real end of input.
	if err := requireEOF(r); err != nil {
		return layerResult{}, err
	}
	gotEncoded := v1.Hash{
		Algorithm: d.Digest.Algorithm,
		Hex:       hex.EncodeToString(encodedHasher.Sum(nil)),
	}
	if gotEncoded != d.Digest {
		return layerResult{}, fmt.Errorf("encoded digest mismatch: computed %s, descriptor declares %s", gotEncoded, d.Digest)
	}
	if decodeErr != nil {
		return layerResult{}, fmt.Errorf("decode layer bytes: %w", decodeErr)
	}

	gotDiffID := v1.Hash{
		Algorithm: "sha256",
		Hex:       hex.EncodeToString(decodedHasher.Sum(nil)),
	}
	return layerResult{
		diffID:  gotDiffID,
		encoded: encoded.read,
		decoded: decoded,
	}, nil
}

// exactReader reads at most a fixed number of bytes from its source while
// hashing them. It reports io.ErrUnexpectedEOF if the source ends first, and
// io.EOF once the fixed number of bytes has been consumed without reading past
// the end of the source.
type exactReader struct {
	r         io.Reader
	hasher    hash.Hash
	remaining int64
	read      int64
}

func (e *exactReader) Read(p []byte) (int, error) {
	if e.remaining <= 0 {
		return 0, io.EOF
	}
	if int64(len(p)) > e.remaining {
		p = p[:e.remaining]
	}
	n, err := e.r.Read(p)
	if n > 0 {
		_, _ = e.hasher.Write(p[:n])
		e.read += int64(n)
		e.remaining -= int64(n)
	}
	if err != nil {
		if errors.Is(err, io.EOF) {
			if e.remaining > 0 {
				return n, io.ErrUnexpectedEOF
			}
			return n, nil
		}
		return n, err
	}
	return n, nil
}

// requireEOF checks that an input has no bytes beyond the bytes already read,
// reading at most one additional byte.
func requireEOF(r io.Reader) error {
	var one [1]byte
	for {
		n, err := r.Read(one[:])
		if n > 0 {
			return errors.New("encoded layer has data beyond the declared size")
		}
		if err == nil {
			continue
		}
		if errors.Is(err, io.EOF) {
			return nil
		}
		return fmt.Errorf("checking end of encoded layer: %w", err)
	}
}
