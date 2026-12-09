// seqprobe builds a handful of DICOM byte streams around sequence encoding,
// parses each one with dicom.Parse and prints what came back. It is meant as a
// quick smoke check for the sequence reader on both well-formed and damaged
// input, plus a rough allocation count for the well-formed cases.
package main

import (
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"runtime"

	"github.com/suyashkumar/dicom"
)

const (
	implicitLE = "1.2.840.10008.1.2"
	explicitLE = "1.2.840.10008.1.2.1"
	undefined  = 0xFFFFFFFF
)

var (
	deep    = flag.Int("deep", 0, "if > 0, only parse one file with this many nested undefined-length sequences")
	dataDir = flag.String("testdata", "testdata", "directory holding the sample .dcm files shipped with the repo")
)

func le16(v uint16) []byte { b := make([]byte, 2); binary.LittleEndian.PutUint16(b, v); return b }
func le32(v uint32) []byte { b := make([]byte, 4); binary.LittleEndian.PutUint32(b, v); return b }

func cat(parts ...[]byte) []byte { return bytes.Join(parts, nil) }

func pad(s string) []byte {
	b := []byte(s)
	if len(b)%2 == 1 {
		b = append(b, 0)
	}
	return b
}

func exShort(g, e uint16, vr string, v []byte) []byte {
	return cat(le16(g), le16(e), []byte(vr), le16(uint16(len(v))), v)
}

func exLong(g, e uint16, vr string, v []byte, vl uint32) []byte {
	return cat(le16(g), le16(e), []byte(vr), []byte{0, 0}, le32(vl), v)
}

func header(ts string) []byte {
	body := cat(exLong(0x0002, 0x0001, "OB", []byte{0, 1}, 2), exShort(0x0002, 0x0010, "UI", pad(ts)))
	return cat(make([]byte, 128), []byte("DICM"), exShort(0x0002, 0x0000, "UL", le32(uint32(len(body)))), body)
}

// implicit VR element
func im(g, e uint16, v []byte, vl uint32) []byte { return cat(le16(g), le16(e), le32(vl), v) }
func imv(g, e uint16, v []byte) []byte           { return im(g, e, v, uint32(len(v))) }

func item(v []byte, vl uint32) []byte { return im(0xFFFE, 0xE000, v, vl) }

var (
	itemDelim = im(0xFFFE, 0xE00D, nil, 0)
	seqDelim  = im(0xFFFE, 0xE0DD, nil, 0)
)

type sample struct {
	name string
	data []byte
}

func samples() []sample {
	patient := imv(0x0010, 0x0010, pad("DOE^JANE"))
	patientID := imv(0x0010, 0x0020, pad("PID-0042"))
	ref := cat(imv(0x0008, 0x1150, pad("1.2.840.10008.5.1.4.1.1.2")), imv(0x0008, 0x1155, pad("1.2.3.4.5.6.7")))
	nested := im(0x0008, 0x1140, cat(item(ref, undefined), itemDelim, seqDelim), undefined)
	undefSeq := im(0x0008, 0x1115, cat(item(cat(ref, nested), undefined), itemDelim, seqDelim), undefined)
	defItem := item(ref, uint32(len(ref)))
	defSeq := im(0x0008, 0x1115, defItem, uint32(len(defItem)))

	exRef := exShort(0x0008, 0x1150, "UI", pad("1.2.840.10008.5.1.4.1.1.4"))
	exSeq := exLong(0x0008, 0x1115, "SQ", cat(item(exRef, undefined), itemDelim, seqDelim), undefined)

	return []sample{
		{"ok/undefined-length nested sequence", cat(header(implicitLE), patient, undefSeq, patientID)},
		{"ok/defined-length sequence", cat(header(implicitLE), patient, defSeq, patientID)},
		{"ok/explicit VR undefined-length sequence", cat(header(explicitLE), exShort(0x0010, 0x0010, "PN", pad("DOE^JANE")), exSeq, exShort(0x0010, 0x0020, "LO", pad("PID-0042")))},
		{"bad/defined-length sequence without items", cat(header(implicitLE), patient, im(0x0008, 0x1115, ref, uint32(len(ref))), patientID)},
		{"bad/item never closed, file ends", cat(header(implicitLE), patient, im(0x0008, 0x1115, item(ref, undefined), undefined))},
		{"bad/sequence delimiter inside item", cat(header(implicitLE), patient, im(0x0008, 0x1115, cat(item(ref, undefined), seqDelim), undefined), patientID)},
	}
}

func parse(data []byte) (n int, err error, panicked any) {
	defer func() { panicked = recover() }()
	ds, err := dicom.Parse(bytes.NewReader(data), int64(len(data)), nil)
	return len(ds.Elements), err, nil
}

func allocs(data []byte) uint64 {
	var a, b runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&a)
	const rounds = 20
	for i := 0; i < rounds; i++ {
		_, _ = dicom.Parse(bytes.NewReader(data), int64(len(data)), nil, dicom.SkipPixelData())
	}
	runtime.ReadMemStats(&b)
	return (b.Mallocs - a.Mallocs) / rounds
}

func report(name string, data []byte, withAllocs bool) {
	n, err, p := parse(data)
	switch {
	case p != nil:
		fmt.Printf("%-45s PANIC: %v\n", name, p)
	case err != nil:
		fmt.Printf("%-45s error: %v\n", name, err)
	default:
		line := fmt.Sprintf("%-45s ok, %d top-level elements", name, n)
		if withAllocs {
			line += fmt.Sprintf(", %d allocs/parse", allocs(data))
		}
		fmt.Println(line)
	}
}

func main() {
	flag.Parse()
	if *deep > 0 {
		lvl := cat(im(0x0008, 0x1115, nil, undefined), item(nil, undefined))
		body := cat(header(implicitLE), imv(0x0010, 0x0010, pad("DOE^JANE")), bytes.Repeat(lvl, *deep))
		body = cat(body, bytes.Repeat(cat(itemDelim, seqDelim), *deep))
		fmt.Printf("nesting depth %d, %d bytes\n", *deep, len(body))
		report(fmt.Sprintf("deep/%d", *deep), body, false)
		return
	}
	for _, s := range samples() {
		report(s.name, s.data, true)
	}
	files, _ := filepath.Glob(filepath.Join(*dataDir, "*.dcm"))
	for _, f := range files {
		data, err := os.ReadFile(f)
		if err != nil {
			continue
		}
		report("file/"+filepath.Base(f), data, true)
	}
}
