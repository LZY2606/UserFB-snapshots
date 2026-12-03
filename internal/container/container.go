// Package container implements the authenticated encrypted document container
// used by the security-training application.
//
// All cryptography comes from the Go standard library (crypto/aes +
// crypto/cipher GCM, crypto/sha256, crypto/rand). No third-party crypto code
// is used, and keys are never derived from passwords: every container gets a
// fresh random 32-byte key.
package container

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
)

const (
	// Magic identifies the container format.
	Magic = "SECBX100"
	// NonceSize is the GCM nonce length in bytes (96-bit).
	NonceSize = 12
	// KeySize is the AES-256 key length in bytes.
	KeySize = 32
	// ChunkSize is the plaintext chunk size: 64 KiB.
	ChunkSize = 64 * 1024
	// TagSize is the GCM authentication tag length.
	TagSize = 16
	// ManifestLen is the fixed plaintext length of the closing manifest
	// record: chunk count (8 bytes) + total plaintext length (8 bytes).
	ManifestLen = 16

	kindData     byte = 0x01
	kindManifest byte = 0x02
	HeaderLen         = NonceSize + 1 + 4 // nonce + kind + ciphertext length
)

var (
	// ErrAuth is returned whenever a record fails authenticated decryption
	// or the container is structurally invalid. It deliberately carries no
	// detail about how far verification got, so callers cannot mistake a
	// partially-authenticated prefix for usable plaintext.
	ErrAuth = errors.New("container: authentication failed or malformed container")

	headerDomain = []byte("secbox-header-v1")
)

// Record framing on disk:
//
//	nonce      [12] random, unique across every record of the container
//	kind       [1]  0x01 = data chunk, 0x02 = closing manifest
//	sealedLen  uint32 big-endian, length of the sealed field that follows
//	sealed     [sealedLen] AES-256-GCM ciphertext || 16-byte tag
//
// AAD for every GCM operation (all integers big-endian):
//
//	sha256( headerDomain || magic || nonce || kind || seq || length )
//
// Data record:     seq    = continuous chunk index (0,1,2,...),
//
//	length = actual plaintext length of this chunk.
//
// Manifest record: seq    = total chunk count,
//
//	length = ManifestLen (16).
//
// The manifest plaintext itself (claimChunks uint64, claimTotal uint64) is
// covered by the GCM tag, so both values are authenticated.
func buildAAD(magic, nonce []byte, kind byte, seq, length uint64) []byte {
	h := sha256.New()
	h.Write(headerDomain)
	h.Write(magic)
	h.Write(nonce)
	h.Write([]byte{kind})
	var buf [8]byte
	binary.BigEndian.PutUint64(buf[:], seq)
	h.Write(buf[:])
	binary.BigEndian.PutUint64(buf[:], length)
	h.Write(buf[:])
	return h.Sum(nil)
}

// GenerateKey returns a fresh random AES-256 key.
func GenerateKey() ([]byte, error) {
	key := make([]byte, KeySize)
	if _, err := io.ReadFull(rand.Reader, key); err != nil {
		return nil, err
	}
	return key, nil
}

func newGCM(key []byte) (cipher.AEAD, error) {
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, err
	}
	return cipher.NewGCM(block)
}

// Encode encrypts plaintext from r into a container written to w using key.
// The key must be exactly KeySize bytes and is normally produced by
// GenerateKey. The manifest record is always written, even for an empty
// input (zero chunks, zero bytes).
func Encode(w io.Writer, r io.Reader, key []byte) (chunkCount uint64, err error) {
	if len(key) != KeySize {
		return 0, fmt.Errorf("container: key must be %d bytes", KeySize)
	}
	g, err := newGCM(key)
	if err != nil {
		return 0, err
	}
	magic := []byte(Magic)
	if _, err := w.Write(magic); err != nil {
		return 0, err
	}

	seen := make(map[[NonceSize]byte]struct{})
	uniqueNonce := func() ([]byte, error) {
		for tries := 0; tries < 8; tries++ {
			nonce := make([]byte, NonceSize)
			if _, err := io.ReadFull(rand.Reader, nonce); err != nil {
				return nil, err
			}
			var arr [NonceSize]byte
			copy(arr[:], nonce)
			if _, dup := seen[arr]; dup {
				continue
			}
			seen[arr] = struct{}{}
			return nonce, nil
		}
		return nil, errors.New("container: could not allocate unique nonce")
	}

	var total, seq uint64
	plain := make([]byte, ChunkSize)
	for {
		n, readErr := io.ReadFull(r, plain)
		if n > 0 {
			nonce, err := uniqueNonce()
			if err != nil {
				return 0, err
			}
			aad := buildAAD(magic, nonce, kindData, seq, uint64(n))
			sealed := g.Seal(nil, nonce, plain[:n], aad)
			if err := writeRecord(w, nonce, kindData, sealed); err != nil {
				return 0, err
			}
			seq++
			total += uint64(n)
		}
		if readErr == io.EOF || readErr == io.ErrUnexpectedEOF {
			break
		}
		if readErr != nil {
			return 0, readErr
		}
	}

	// Authenticated closing manifest. Its nonce is drawn from the same pool
	// as the data records, so it can never equal a data nonce.
	nonce, err := uniqueNonce()
	if err != nil {
		return 0, err
	}
	manifest := make([]byte, ManifestLen)
	binary.BigEndian.PutUint64(manifest[0:8], seq)
	binary.BigEndian.PutUint64(manifest[8:16], total)
	aad := buildAAD(magic, nonce, kindManifest, seq, ManifestLen)
	sealed := g.Seal(nil, nonce, manifest, aad)
	if err := writeRecord(w, nonce, kindManifest, sealed); err != nil {
		return 0, err
	}
	return seq, nil
}

func writeRecord(w io.Writer, nonce []byte, kind byte, sealed []byte) error {
	if _, err := w.Write(nonce); err != nil {
		return err
	}
	if _, err := w.Write([]byte{kind}); err != nil {
		return err
	}
	var lenBuf [4]byte
	binary.BigEndian.PutUint32(lenBuf[:], uint32(len(sealed)))
	if _, err := w.Write(lenBuf[:]); err != nil {
		return err
	}
	if _, err := w.Write(sealed); err != nil {
		return err
	}
	return nil
}

// Decoder performs the mandated two-pass decryption.
//
// Pass 1 verifies the whole container (every GCM tag, header digest,
// continuous sequence, actual chunk length, nonce uniqueness and the closing
// manifest) before any plaintext is exposed. Decrypted pass-1 bytes are
// discarded immediately; only record offsets and lengths survive.
//
// Pass 2 re-opens the records and streams plaintext one chunk at a time. No
// more than one plaintext chunk is held by the decoder at any moment, so the
// whole pipeline never keeps more than two plaintext chunks in memory
// simultaneously.
type Decoder struct {
	g      cipher.AEAD
	magic  []byte
	reader io.ReadSeeker

	// pass-1 metadata of the verified data records
	offsets []int64
	lengths []int
	chunks  uint64
	total   uint64

	pass2     bool
	nextSeq   uint64
	emitted   uint64
	closed    bool
	nonceSeen map[[NonceSize]byte]struct{}
}

// NewDecoder runs pass 1 against r and returns a Decoder ready for pass-2
// streaming. On any failure ErrAuth is returned, all intermediate state is
// dropped and no plaintext is made available.
func NewDecoder(r io.ReadSeeker, key []byte) (*Decoder, error) {
	if len(key) != KeySize {
		return nil, fmt.Errorf("container: key must be %d bytes", KeySize)
	}
	g, err := newGCM(key)
	if err != nil {
		return nil, err
	}
	d := &Decoder{
		g:         g,
		magic:     []byte(Magic),
		reader:    r,
		nonceSeen: make(map[[NonceSize]byte]struct{}),
	}
	if err := d.verify(); err != nil {
		return nil, err
	}
	return d, nil
}

// fail discards every intermediate state so a later, legitimate import
// cannot be polluted by the failed attempt.
func (d *Decoder) fail() error {
	d.offsets = nil
	d.lengths = nil
	d.chunks = 0
	d.total = 0
	d.pass2 = false
	d.closed = true
	d.nonceSeen = nil
	return ErrAuth
}

func (d *Decoder) readFull(b []byte) error {
	_, err := io.ReadFull(d.reader, b)
	return err
}

// verify is pass 1. Nothing decrypted here is returned to the caller.
func (d *Decoder) verify() error {
	magicBuf := make([]byte, len(Magic))
	if err := d.readFull(magicBuf); err != nil {
		return d.fail()
	}
	if string(magicBuf) != Magic {
		return d.fail()
	}

	var seq uint64
	var offset int64 = int64(len(Magic))
	var gotManifest bool

	for {
		head := make([]byte, HeaderLen)
		err := d.readFull(head)
		if err == io.EOF {
			break
		}
		if err != nil {
			return d.fail()
		}
		nonce := make([]byte, NonceSize)
		copy(nonce, head[:NonceSize])
		kind := head[NonceSize]
		sealedLen := int(binary.BigEndian.Uint32(head[NonceSize+1:]))
		if sealedLen < TagSize || sealedLen > ChunkSize+TagSize {
			return d.fail()
		}
		sealed := make([]byte, sealedLen)
		if err := d.readFull(sealed); err != nil {
			return d.fail()
		}

		var arr [NonceSize]byte
		copy(arr[:], nonce)
		if _, dup := d.nonceSeen[arr]; dup {
			// Reused nonce between any two records (data or manifest).
			return d.fail()
		}
		d.nonceSeen[arr] = struct{}{}

		switch kind {
		case kindData:
			if gotManifest {
				return d.fail() // no data may follow the closing manifest
			}
			plainLen := sealedLen - TagSize
			aad := buildAAD(d.magic, nonce, kindData, seq, uint64(plainLen))
			pt, err := d.g.Open(nil, nonce, sealed, aad)
			if err != nil || len(pt) != plainLen {
				return d.fail()
			}
			d.offsets = append(d.offsets, offset)
			d.lengths = append(d.lengths, plainLen)
			seq++
		case kindManifest:
			if gotManifest {
				return d.fail() // exactly one manifest
			}
			aad := buildAAD(d.magic, nonce, kindManifest, seq, ManifestLen)
			mt, err := d.g.Open(nil, nonce, sealed, aad)
			if err != nil || len(mt) != ManifestLen {
				return d.fail()
			}
			claimChunks := binary.BigEndian.Uint64(mt[0:8])
			claimTotal := binary.BigEndian.Uint64(mt[8:16])
			if claimChunks != seq {
				return d.fail()
			}
			d.chunks = claimChunks
			d.total = claimTotal
			gotManifest = true
			// The manifest must be the final record: next byte must be EOF.
			trailing := make([]byte, 1)
			if _, terr := d.reader.Read(trailing); terr != io.EOF {
				return d.fail()
			}
		default:
			return d.fail()
		}

		offset += int64(HeaderLen + sealedLen)
	}

	if !gotManifest {
		return d.fail() // truncated container or missing closing manifest
	}
	if d.chunks != seq || int(d.chunks) != len(d.offsets) {
		return d.fail()
	}
	// Cross-check the authenticated total length against the authenticated
	// per-chunk lengths: every chunk but the last must be a full 64 KiB.
	var sum uint64
	for i, n := range d.lengths {
		if uint64(i) < d.chunks-1 && n != ChunkSize {
			return d.fail()
		}
		sum += uint64(n)
	}
	if sum != d.total {
		return d.fail()
	}
	if d.chunks == 0 && d.total != 0 {
		return d.fail()
	}
	return nil
}

// ChunkCount returns the authenticated total number of data chunks.
func (d *Decoder) ChunkCount() uint64 { return d.chunks }

// TotalSize returns the authenticated total plaintext length in bytes.
func (d *Decoder) TotalSize() uint64 { return d.total }

// Next decrypts and returns the next plaintext chunk in pass 2. It returns
// io.EOF after the final chunk. The returned slice is only retained until
// the following call; callers must copy any bytes they need to keep.
func (d *Decoder) Next() ([]byte, error) {
	if d.closed {
		return nil, ErrAuth
	}
	if !d.pass2 {
		pos, err := d.reader.Seek(int64(len(Magic)), io.SeekStart)
		if err != nil || pos != int64(len(Magic)) {
			return nil, d.fail()
		}
		d.pass2 = true
	}
	if d.nextSeq >= d.chunks {
		d.closed = true
		return nil, io.EOF
	}
	idx := int(d.nextSeq)
	wantOffset := d.offsets[idx]
	if pos, err := d.reader.Seek(wantOffset, io.SeekStart); err != nil || pos != wantOffset {
		return nil, d.fail()
	}
	head := make([]byte, HeaderLen)
	if err := d.readFull(head); err != nil {
		return nil, d.fail()
	}
	nonce := make([]byte, NonceSize)
	copy(nonce, head[:NonceSize])
	if head[NonceSize] != kindData {
		return nil, d.fail()
	}
	sealedLen := int(binary.BigEndian.Uint32(head[NonceSize+1:]))
	if sealedLen < TagSize || sealedLen > ChunkSize+TagSize {
		return nil, d.fail()
	}
	sealed := make([]byte, sealedLen)
	if err := d.readFull(sealed); err != nil {
		return nil, d.fail()
	}
	plainLen := sealedLen - TagSize
	if plainLen != d.lengths[idx] {
		return nil, d.fail()
	}
	aad := buildAAD(d.magic, nonce, kindData, d.nextSeq, uint64(plainLen))
	pt, err := d.g.Open(nil, nonce, sealed, aad)
	if err != nil {
		return nil, d.fail()
	}
	d.emitted += uint64(len(pt))
	d.nextSeq++
	if d.nextSeq == d.chunks && d.emitted != d.total {
		return nil, d.fail()
	}
	return pt, nil
}
