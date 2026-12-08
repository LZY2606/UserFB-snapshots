// Package rlp implements the subset of Recursive Length Prefix encoding used
// by the freezer metadata file: a flat list of unsigned integer fields.
package rlp

import (
	"bufio"
	"encoding/binary"
	"errors"
	"io"
	"reflect"
)

var (
	errNotStructPtr = errors.New("rlp: value must be a pointer to a struct of unsigned integers")
	errBadInput     = errors.New("rlp: malformed input")
)

func putUint(buf []byte, v uint64) []byte {
	switch {
	case v == 0:
		return append(buf, 0x80)
	case v < 0x80:
		return append(buf, byte(v))
	}
	var tmp [8]byte
	binary.BigEndian.PutUint64(tmp[:], v)
	i := 0
	for tmp[i] == 0 {
		i++
	}
	buf = append(buf, 0x80+byte(8-i))
	return append(buf, tmp[i:]...)
}

func fields(v interface{}) (reflect.Value, error) {
	rv := reflect.ValueOf(v)
	if rv.Kind() != reflect.Ptr || rv.Elem().Kind() != reflect.Struct {
		return reflect.Value{}, errNotStructPtr
	}
	return rv.Elem(), nil
}

// EncodeToBytes encodes a pointer to a struct of unsigned integers as an RLP list.
func EncodeToBytes(v interface{}) ([]byte, error) {
	s, err := fields(v)
	if err != nil {
		return nil, err
	}
	var payload []byte
	for i := 0; i < s.NumField(); i++ {
		f := s.Field(i)
		switch f.Kind() {
		case reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64:
			payload = putUint(payload, f.Uint())
		default:
			return nil, errNotStructPtr
		}
	}
	if len(payload) > 55 {
		return nil, errors.New("rlp: list too long")
	}
	return append([]byte{0xc0 + byte(len(payload))}, payload...), nil
}

// Decode reads one RLP list from r into a pointer to a struct of unsigned
// integers. The list must contain exactly as many items as the struct has fields.
func Decode(r io.Reader, v interface{}) error {
	s, err := fields(v)
	if err != nil {
		return err
	}
	br := bufio.NewReader(r)
	h, err := br.ReadByte()
	if err != nil {
		return err
	}
	if h < 0xc0 || h > 0xf7 {
		return errBadInput
	}
	payload := make([]byte, int(h-0xc0))
	if _, err := io.ReadFull(br, payload); err != nil {
		return err
	}
	for i := 0; i < s.NumField(); i++ {
		if len(payload) == 0 {
			return errBadInput
		}
		b := payload[0]
		var val uint64
		switch {
		case b < 0x80:
			val, payload = uint64(b), payload[1:]
		case b <= 0x88:
			n := int(b - 0x80)
			if len(payload) < 1+n || (n == 1 && payload[1] < 0x80) || (n > 1 && payload[1] == 0) {
				return errBadInput
			}
			for _, c := range payload[1 : 1+n] {
				val = val<<8 | uint64(c)
			}
			payload = payload[1+n:]
		default:
			return errBadInput
		}
		f := s.Field(i)
		if f.OverflowUint(val) {
			return errBadInput
		}
		f.SetUint(val)
	}
	if len(payload) != 0 {
		return errBadInput
	}
	return nil
}
