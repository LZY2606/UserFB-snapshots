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

func readOctal(s string) int64 {
	i, _ := strconv.ParseInt(s, 8, 64)
	return i
}

// readODCHeader reads an odc header whose magic has already been consumed.
func readODCHeader(r io.Reader) (*Header, error) {
	var buf [70]byte
	if _, err := io.ReadFull(r, buf[:]); err != nil {
		return nil, err
	}
	asc := string(buf[:])
	hdr := &Header{
		DeviceID: int(readOctal(asc[0:6])),
		Inode:    readOctal(asc[6:12]),
		Mode:     FileMode(readOctal(asc[12:18])),
		Uid:      int(readOctal(asc[18:24])),
		Guid:     int(readOctal(asc[24:30])),
		Links:    int(readOctal(asc[30:36])),
		ModTime:  time.Unix(readOctal(asc[42:53]), 0),
		Size:     readOctal(asc[59:70]),
	}
	if hdr.Size > odcMaxFileSize {
		return nil, ErrHeader
	}
	nameSize := readOctal(asc[53:59])
	if nameSize < 1 || nameSize > svr4MaxNameSize {
		return nil, ErrHeader
	}
	name := make([]byte, nameSize)
	if _, err := io.ReadFull(r, name); err != nil {
		return nil, err
	}
	hdr.Name = string(name[:nameSize-1])
	if hdr.Name == headerEOF {
		return nil, io.EOF
	}

	if hdr.Mode&^ModePerm == ModeSymlink {
		if hdr.Size < 1 || hdr.Size > svr4MaxNameSize {
			return nil, ErrHeader
		}
		b := make([]byte, hdr.Size)
		if _, err := io.ReadFull(r, b); err != nil {
			return nil, err
		}
		hdr.Linkname = string(b)
		hdr.Size = 0
	}
	return hdr, nil
}
