package cpio

import (
	"io"
	"strconv"
	"time"
)

// Portable ASCII format ("odc", POSIX.1 cpio, magic 070707). All numeric
// fields are octal; there is no padding after the name or the file data.

const odcMaxFileSize = 077777777777

var odcMagic = []byte{0x30, 0x37, 0x30, 0x37, 0x30, 0x37} // 070707

func readOctal(s string) (int64, bool) {
	i, err := strconv.ParseUint(s, 8, 64)
	if err != nil || i > odcMaxFileSize {
		return 0, false
	}
	return int64(i), true
}

// readODCHeader reads an odc header whose magic has already been consumed.
func readODCHeader(r io.Reader) (*Header, error) {
	var buf [70]byte
	if err := readFull(r, buf[:]); err != nil {
		return nil, err
	}
	asc := string(buf[:])
	var vals [8]int64
	for i, s := range [...]string{
		asc[0:6],   // device
		asc[6:12],  // inode
		asc[12:18], // mode
		asc[18:24], // uid
		asc[24:30], // gid
		asc[30:36], // nlink
		asc[42:53], // mtime
		asc[59:70], // filesize
	} {
		v, ok := readOctal(s)
		if !ok {
			return nil, ErrHeader
		}
		vals[i] = v
	}
	hdr := &Header{
		DeviceID: int(vals[0]),
		Inode:    vals[1],
		Mode:     FileMode(vals[2]),
		Uid:      int(vals[3]),
		Guid:     int(vals[4]),
		Links:    int(vals[5]),
		ModTime:  time.Unix(vals[6], 0),
		Size:     vals[7],
	}
	if hdr.Size > odcMaxFileSize {
		return nil, ErrHeader
	}
	nameSize, ok := readOctal(asc[53:59])
	if !ok || nameSize < 1 || nameSize > svr4MaxNameSize {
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
