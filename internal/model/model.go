// Package model defines the simulated one-time-programmable (OTP) device image.
//
// A bank is a set of one-way bits: blank is 1, programming burns a bit to 0 and
// it can never return to 1. Data is 16 bits, group parity is 4 bits and the
// commit marker is a single bit (0 = committed, 1 = uncommitted).
package model

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
)

const (
	BankCount   = 8
	DataMask    = 0xFFFF
	ParityMask  = 0x0F
	ModeMask    = 0x00FF
	CalMask     = 0xFF00
	BlankData   = 0xFFFF
	BlankParity = 0x0F
)

// Bank is one ordered configuration bank. Commit 0 means committed.
type Bank struct {
	Data   uint16 `json:"data"`
	Parity uint8  `json:"parity"`
	Commit uint8  `json:"commit"`
}

// Image is the whole device: exactly eight banks in programming order.
type Image struct {
	Banks [BankCount]Bank `json:"banks"`
}

// ImageFile mirrors the on-disk JSON so we can reject images with the wrong
// number of banks and give a useful error instead of a silent zero value.
type ImageFile struct {
	Banks []Bank `json:"banks"`
}

// ErrInvalidImage describes a malformed device image.
var ErrInvalidImage = errors.New("invalid device image")

// Parse decodes and validates an image. Every field is range checked because a
// malformed image must never be treated as a partially known device.
func Parse(raw []byte) (Image, error) {
	var parsed ImageFile
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&parsed); err != nil {
		return Image{}, fmt.Errorf("%w: %v", ErrInvalidImage, err)
	}
	if len(parsed.Banks) != BankCount {
		return Image{}, fmt.Errorf("%w: expected %d banks, got %d", ErrInvalidImage, BankCount, len(parsed.Banks))
	}
	var img Image
	for i, b := range parsed.Banks {
		if b.Parity > ParityMask {
			return Image{}, fmt.Errorf("%w: bank %d parity %d exceeds 4 bits", ErrInvalidImage, i, b.Parity)
		}
		if b.Commit != 0 && b.Commit != 1 {
			return Image{}, fmt.Errorf("%w: bank %d commit %d must be 0 or 1", ErrInvalidImage, i, b.Commit)
		}
		img.Banks[i] = b
	}
	return img, nil
}

// Load reads and validates an image file.
func Load(path string) (Image, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return Image{}, fmt.Errorf("read device image %q: %w", path, err)
	}
	return Parse(raw)
}

// Bytes returns the canonical byte serialization used for the image digest.
// A plan is bound to this digest, so field order and whitespace must be stable.
func (img Image) Bytes() []byte {
	out, err := json.Marshal(img)
	if err != nil {
		panic(err) // Image has only fixed-size integer fields; marshalling cannot fail.
	}
	return out
}

// Digest is the SHA-256 of the canonical image bytes, lower-case hex.
func (img Image) Digest() string {
	sum := sha256.Sum256(img.Bytes())
	return hex.EncodeToString(sum[:])
}

// Save persists an image atomically: a temporary file is written and fsynced,
// then renamed over the destination. A crash therefore leaves either the old
// image or the fully persisted new image, never a half-written JSON file.
func Save(path string, img Image) error {
	out, err := json.MarshalIndent(img, "", "  ")
	if err != nil {
		return err
	}
	out = append(out, '\n')
	dir := filepath.Dir(path)
	tmp, err := os.CreateTemp(dir, ".device-image-*.json")
	if err != nil {
		return fmt.Errorf("create temp image: %w", err)
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName)
	if _, err := tmp.Write(out); err != nil {
		tmp.Close()
		return fmt.Errorf("write temp image: %w", err)
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		return fmt.Errorf("sync temp image: %w", err)
	}
	if err := tmp.Close(); err != nil {
		return fmt.Errorf("close temp image: %w", err)
	}
	if err := os.Rename(tmpName, path); err != nil {
		return fmt.Errorf("replace device image: %w", err)
	}
	// Fsync the directory so the rename itself is durable across a crash.
	if d, err := os.Open(dir); err == nil {
		_ = d.Sync()
		_ = d.Close()
	}
	return nil
}

// ComputeParity computes the four group-parity bits. Parity bit j is the XOR of
// data bits 4j..4j+3 (j = 0..3).
func ComputeParity(data uint16) uint8 {
	var parity uint8
	for j := 0; j < 4; j++ {
		nibble := (data >> (4 * j)) & 0xF
		x := (nibble & 1) ^ ((nibble >> 1) & 1) ^ ((nibble >> 2) & 1) ^ ((nibble >> 3) & 1)
		parity |= uint8(x) << j
	}
	return parity
}

// ParityOK reports whether a bank's stored parity matches its stored data.
func ParityOK(b Bank) bool {
	return ComputeParity(b.Data) == b.Parity
}

// Burnable reports whether every bit the desired value needs as 1 is still 1 in
// the old value. Programming can only clear bits, so this is the exact
// compatibility test for a single field.
func Burnable(old, desired uint16) bool {
	return old&desired == desired
}

// BurnBits returns the bit positions that programming will change (old 1 -> new 0).
func BurnBits(old, desired uint16) []int {
	bits := make([]int, 0, 16)
	for bit := 0; bit < 16; bit++ {
		mask := uint16(1) << bit
		if old&mask != 0 && desired&mask == 0 {
			bits = append(bits, bit)
		}
	}
	return bits
}

// ConflictBits returns the bit positions that make programming impossible
// (old 0 but desired 1). These are the irreversible conflicts shown in the UI.
func ConflictBits(old, desired uint16) []int {
	bits := make([]int, 0, 16)
	for bit := 0; bit < 16; bit++ {
		mask := uint16(1) << bit
		if old&mask == 0 && desired&mask != 0 {
			bits = append(bits, bit)
		}
	}
	return bits
}

// ActiveBank returns the index of the highest committed bank (commit == 0), or
// -1 when the image has no committed configuration. Lower committed banks are
// historical and are never used as a fallback.
func (img Image) ActiveBank() int {
	for i := BankCount - 1; i >= 0; i-- {
		if img.Banks[i].Commit == 0 {
			return i
		}
	}
	return -1
}

// DataHex renders 16 bits as a four-digit hexadecimal string.
func DataHex(v uint16) string {
	return fmt.Sprintf("%04X", v)
}

// ParityHex renders the four parity bits as a single hexadecimal digit.
func ParityHex(v uint8) string {
	return fmt.Sprintf("%X", v&ParityMask)
}
