package cpio

import (
	"bytes"
	"fmt"
	"io"
	"strconv"
	"time"
)

const (
	svr4MaxNameSize = 4096 // MAX_PATH
	svr4MaxFileSize = 4294967295
)

var svr4Magic = []byte{0x30, 0x37, 0x30, 0x37, 0x30, 0x31} // 070701

// validSVR4Magic reports whether magic is an acceptable "newc" (070701) or
// "crc" (070702) magic value.
func validSVR4Magic(magic []byte) bool {
	if len(magic) != len(svr4Magic) || !bytes.Equal(magic[:5], svr4Magic[:5]) {
		return false
	}
	return magic[5] == '1' || magic[5] == '2'
}

func readHex(s string) (int64, bool) {
	i, err := strconv.ParseUint(s, 16, 64)
	if err != nil || i > svr4MaxFileSize {
		return 0, false
	}
	return int64(i), true
}

func writeHex(b []byte, i int64) {
	// i needs to be in range of uint32
	copy(b, fmt.Sprintf("%08X", i))
}

// readName reads a NUL-terminated name field of nameSize bytes. A name that is
// empty, unterminated, or contains an embedded NUL is rejected.
func readName(r io.Reader, nameSize int64) (string, error) {
	if nameSize < 2 || nameSize > svr4MaxNameSize {
		return "", ErrHeader
	}
	name := make([]byte, nameSize)
	if err := readFull(r, name); err != nil {
		return "", err
	}
	if name[nameSize-1] != 0 {
		return "", ErrHeader
	}
	for _, b := range name[:nameSize-1] {
		if b == 0 {
			return "", ErrHeader
		}
	}
	return string(name[:nameSize-1]), nil
}

func readSVR4Header(r io.Reader, magic []byte) (*Header, error) {
	var buf [110]byte
	copy(buf[:], magic)
	if err := readFull(r, buf[len(magic):]); err != nil {
		return nil, err
	}

	// TODO: check endianness

	// check magic
	hasCRC := false
	if !bytes.HasPrefix(buf[:], svr4Magic[:5]) {
		return nil, ErrHeader
	}
	if buf[5] == '2' {
		hasCRC = true
	} else if buf[5] != '1' {
		return nil, ErrHeader
	}

	asc := string(buf[:])
	var vals [9]int64
	for i, s := range [...]string{
		asc[6:14],    // inode
		asc[14:22],   // mode
		asc[22:30],   // uid
		asc[30:38],   // gid
		asc[38:46],   // nlink
		asc[46:54],   // mtime
		asc[54:62],   // filesize
		asc[94:102],  // namesize
		asc[102:110], // check
	} {
		v, ok := readHex(s)
		if !ok {
			return nil, ErrHeader
		}
		vals[i] = v
	}
	inode, mode := vals[0], vals[1]
	uid, gid := vals[2], vals[3]
	links, mtime := vals[4], vals[5]
	size, nameSize, checksum := vals[6], vals[7], vals[8]

	hdr := &Header{
		Inode:   inode,
		Mode:    FileMode(mode),
		Uid:     int(uid),
		Guid:    int(gid),
		Links:   int(links),
		ModTime: time.Unix(mtime, 0),
		Size:    size,
		hasCRC:  hasCRC,
	}
	if hdr.Size > svr4MaxFileSize {
		return nil, ErrHeader
	}
	if nameSize < 1 || nameSize > svr4MaxNameSize {
		return nil, ErrHeader
	}
	hdr.Checksum = uint32(checksum)
	if !hasCRC && hdr.Checksum != 0 {
		return nil, ErrHeader
	}

	name, err := readName(r, nameSize)
	if err != nil {
		return nil, err
	}
	hdr.Name = name
	if hdr.Name == headerEOF {
		return nil, io.EOF
	}

	// store padding between end of file and next header
	hdr.pad = (4 - (hdr.Size % 4)) % 4

	// skip to end of header/start of file
	pad := (4 - (len(buf)+len(name)+1)%4) % 4
	if pad > 0 {
		if err := readFull(r, buf[:pad]); err != nil {
			return nil, err
		}
	}

	// read link name
	if hdr.Mode&^ModePerm == ModeSymlink {
		if hdr.Size < 1 || hdr.Size > svr4MaxNameSize {
			return nil, ErrHeader
		}
		b := make([]byte, hdr.Size)
		if err := readFull(r, b); err != nil {
			return nil, err
		}
		hdr.Linkname = string(b)
		hdr.Size = 0
	}

	return hdr, nil
}

func writeSVR4Header(w io.Writer, hdr *Header) (pad int64, err error) {
	var hdrBuf [110]byte
	for i := 0; i < len(hdrBuf); i++ {
		hdrBuf[i] = '0'
	}
	magic := append([]byte(nil), svr4Magic...)
	if hdr.Checksum != 0 {
		magic[5] = 0x32
	}
	copy(hdrBuf[:], magic)
	writeHex(hdrBuf[6:14], hdr.Inode)
	writeHex(hdrBuf[14:22], int64(hdr.Mode))
	writeHex(hdrBuf[22:30], int64(hdr.Uid))
	writeHex(hdrBuf[30:38], int64(hdr.Guid))
	writeHex(hdrBuf[38:46], int64(hdr.Links))
	if !hdr.ModTime.IsZero() {
		writeHex(hdrBuf[46:54], hdr.ModTime.Unix())
	}
	writeHex(hdrBuf[54:62], hdr.Size)
	writeHex(hdrBuf[94:102], int64(len(hdr.Name)+1))
	if hdr.Checksum != 0 {
		writeHex(hdrBuf[102:110], int64(hdr.Checksum))
	}

	// write header
	_, err = w.Write(hdrBuf[:])
	if err != nil {
		return
	}

	// write filename
	_, err = io.WriteString(w, hdr.Name+"\x00")
	if err != nil {
		return
	}

	// pad to end of filename
	npad := (4 - ((len(hdrBuf) + len(hdr.Name) + 1) % 4)) % 4
	_, err = w.Write(zeroBlock[:npad])
	if err != nil {
		return
	}

	// compute padding to end of file
	pad = (4 - (hdr.Size % 4)) % 4
	return
}
