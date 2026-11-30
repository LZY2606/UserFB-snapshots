package tasksupport

import (
	"archive/tar"
	"archive/zip"
	"bytes"
	"errors"
	"io"
	"io/fs"
	"math"
	"testing"

	safetar "github.com/google/safearchive/tar"
	safezip "github.com/google/safearchive/zip"
	"github.com/google/safearchive/task_support/taskcheck"
)

// --- fixtures ---------------------------------------------------------------

type tarEntry struct {
	name string
	typ  byte
	mode int64
	size int
	body string
	link string
}

func makeTar(entries ...tarEntry) []byte {
	var buf bytes.Buffer
	tw := tar.NewWriter(&buf)
	for _, e := range entries {
		typ := e.typ
		if typ == 0 {
			typ = tar.TypeReg
		}
		hdr := &tar.Header{
			Name:     e.name,
			Typeflag: typ,
			Mode:     e.mode,
			Size:     int64(e.size),
			Linkname: e.link,
		}
		if err := tw.WriteHeader(hdr); err != nil {
			panic("tar fixture header " + e.name + ": " + err.Error())
		}
		if e.size > 0 {
			if _, err := io.WriteString(tw, e.body); err != nil {
				panic("tar fixture body " + e.name + ": " + err.Error())
			}
		}
	}
	if err := tw.Close(); err != nil {
		panic("tar fixture close: " + err.Error())
	}
	return buf.Bytes()
}

// docArchive is a directory plus two regular members of three bytes each.
func docTarBytes() []byte {
	return makeTar(
		tarEntry{name: "doc/", typ: tar.TypeDir, mode: 0755},
		tarEntry{name: "doc/a.txt", mode: 0644, size: 3, body: "aaa"},
		tarEntry{name: "doc/b.txt", mode: 0644, size: 3, body: "bbb"},
	)
}

type zipEntry struct {
	name string
	mode fs.FileMode // zero means a plain file created with Create
	body string
}

func makeZip(entries ...zipEntry) []byte {
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	for _, e := range entries {
		if e.mode == 0 {
			w, err := zw.Create(e.name)
			if err != nil {
				panic("zip fixture header " + e.name + ": " + err.Error())
			}
			if _, err := io.WriteString(w, e.body); err != nil {
				panic("zip fixture body " + e.name + ": " + err.Error())
			}
			continue
		}
		hdr := &zip.FileHeader{Name: e.name, Method: zip.Deflate}
		hdr.SetMode(e.mode)
		w, err := zw.CreateHeader(hdr)
		if err != nil {
			panic("zip fixture header " + e.name + ": " + err.Error())
		}
		if _, err := io.WriteString(w, e.body); err != nil {
			panic("zip fixture body " + e.name + ": " + err.Error())
		}
	}
	if err := zw.Close(); err != nil {
		panic("zip fixture close: " + err.Error())
	}
	return buf.Bytes()
}

func docZipBytes() []byte {
	return makeZip(
		zipEntry{name: "doc/", mode: fs.ModeDir | 0755},
		zipEntry{name: "doc/a.txt", body: "aaa"},
		zipEntry{name: "doc/b.txt", body: "bbb"},
	)
}

func emptyTarBytes() []byte {
	return makeTar()
}

func emptyZipBytes() []byte {
	return makeZip()
}

// failingReaderAt always fails its reads, simulating an ordinary I/O error.
type failingReaderAt struct{ err error }

func (f failingReaderAt) ReadAt([]byte, int64) (int, error) { return 0, f.err }

// --- normal / exact-limit / directory --------------------------------------

func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// TAR: ordinary multi-member archive with a directory.
		tarData := docTarBytes()
		gotTar, err := safetar.ValidateTarBudget(bytes.NewReader(tarData), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 6})
		c.Check(err == nil, "tar normal: unexpected error: %v", err)
		c.Check(gotTar == (safetar.BudgetSummary{Entries: 3, Bytes: 6}),
			"tar normal summary: got %+v", gotTar)

		// TAR: exactly at every limit is accepted.
		gotTarExact, err := safetar.ValidateTarBudget(bytes.NewReader(tarData), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 6})
		c.Check(err == nil, "tar exact limit: unexpected error: %v", err)
		c.Check(gotTarExact == (safetar.BudgetSummary{Entries: 3, Bytes: 6}),
			"tar exact limit summary: got %+v", gotTarExact)

		// TAR: a directory counts as an entry but contributes no bytes.
		dirOnly := makeTar(tarEntry{name: "only/", typ: tar.TypeDir, mode: 0755})
		gotTarDir, err := safetar.ValidateTarBudget(bytes.NewReader(dirOnly), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 1, MemberBytes: 0, TotalBytes: 0})
		c.Check(err == nil, "tar directory: unexpected error: %v", err)
		c.Check(gotTarDir == (safetar.BudgetSummary{Entries: 1, Bytes: 0}),
			"tar directory summary: got %+v", gotTarDir)

		// TAR: duplicate visible names are counted once per occurrence.
		dupTar := makeTar(
			tarEntry{name: "same.txt", mode: 0644, size: 2, body: "aa"},
			tarEntry{name: "same.txt", mode: 0644, size: 2, body: "bb"},
		)
		gotTarDup, err := safetar.ValidateTarBudget(bytes.NewReader(dupTar), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 2, MemberBytes: 2, TotalBytes: 4})
		c.Check(err == nil, "tar duplicates: unexpected error: %v", err)
		c.Check(gotTarDup == (safetar.BudgetSummary{Entries: 2, Bytes: 4}),
			"tar duplicate summary: got %+v", gotTarDup)

		// TAR: counting happens after the security mode is applied.
		symlinkTar := makeTar(
			tarEntry{name: "link", typ: tar.TypeSymlink, mode: 0777, link: "/"},
			tarEntry{name: "link/etc/passwd", mode: 0644, size: 4, body: "root"},
		)
		gotTarSec, err := safetar.ValidateTarBudget(bytes.NewReader(symlinkTar),
			safetar.SanitizeFilenames|safetar.PreventSymlinkTraversal,
			safetar.Budget{Entries: 1, MemberBytes: 0, TotalBytes: 0})
		c.Check(err == nil, "tar security mode: unexpected error: %v", err)
		c.Check(gotTarSec == (safetar.BudgetSummary{Entries: 1, Bytes: 0}),
			"tar security-filtered summary: got %+v", gotTarSec)
		gotTarUnsafe, err := safetar.ValidateTarBudget(bytes.NewReader(symlinkTar), 0,
			safetar.Budget{Entries: 2, MemberBytes: 4, TotalBytes: 4})
		c.Check(err == nil, "tar without security mode: unexpected error: %v", err)
		c.Check(gotTarUnsafe == (safetar.BudgetSummary{Entries: 2, Bytes: 4}),
			"tar unfiltered summary: got %+v", gotTarUnsafe)

		// ZIP: ordinary multi-member archive with a directory.
		zipData := docZipBytes()
		gotZip, err := safezip.ValidateZipBudget(bytes.NewReader(zipData), int64(len(zipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 6})
		c.Check(err == nil, "zip normal: unexpected error: %v", err)
		c.Check(gotZip == (safezip.BudgetSummary{Entries: 3, Bytes: 6}),
			"zip normal summary: got %+v", gotZip)

		// ZIP: exactly at every limit is accepted.
		gotZipExact, err := safezip.ValidateZipBudget(bytes.NewReader(zipData), int64(len(zipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 6})
		c.Check(err == nil, "zip exact limit: unexpected error: %v", err)
		c.Check(gotZipExact == (safezip.BudgetSummary{Entries: 3, Bytes: 6}),
			"zip exact limit summary: got %+v", gotZipExact)

		// ZIP: a directory counts as an entry but contributes no bytes.
		dirZipData := makeZip(zipEntry{name: "only/", mode: fs.ModeDir | 0755})
		gotZipDir, err := safezip.ValidateZipBudget(bytes.NewReader(dirZipData), int64(len(dirZipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 1, MemberBytes: 0, TotalBytes: 0})
		c.Check(err == nil, "zip directory: unexpected error: %v", err)
		c.Check(gotZipDir == (safezip.BudgetSummary{Entries: 1, Bytes: 0}),
			"zip directory summary: got %+v", gotZipDir)

		// ZIP: duplicate visible names are counted once per occurrence.
		dupZipData := makeZip(
			zipEntry{name: "same.txt", body: "aa"},
			zipEntry{name: "same.txt", body: "bb"},
		)
		gotZipDup, err := safezip.ValidateZipBudget(bytes.NewReader(dupZipData), int64(len(dupZipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 2, MemberBytes: 2, TotalBytes: 4})
		c.Check(err == nil, "zip duplicates: unexpected error: %v", err)
		c.Check(gotZipDup == (safezip.BudgetSummary{Entries: 2, Bytes: 4}),
			"zip duplicate summary: got %+v", gotZipDup)

		// ZIP: special entries are dropped by the security mode before counting.
		specialZipData := makeZip(
			zipEntry{name: "dev", mode: fs.ModeDevice | 0600, body: "x"},
			zipEntry{name: "keep.txt", body: "ok"},
		)
		gotZipSec, err := safezip.ValidateZipBudget(bytes.NewReader(specialZipData), int64(len(specialZipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 1, MemberBytes: 2, TotalBytes: 2})
		c.Check(err == nil, "zip security mode: unexpected error: %v", err)
		c.Check(gotZipSec == (safezip.BudgetSummary{Entries: 1, Bytes: 2}),
			"zip security-filtered summary: got %+v", gotZipSec)

		// Oversized budgets must not wrap around.
		gotTarWide, err := safetar.ValidateTarBudget(bytes.NewReader(tarData), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: math.MaxUint64, MemberBytes: math.MaxUint64, TotalBytes: math.MaxUint64})
		c.Check(err == nil, "tar wide budget: unexpected error: %v", err)
		c.Check(gotTarWide == (safetar.BudgetSummary{Entries: 3, Bytes: 6}),
			"tar wide budget summary: got %+v", gotTarWide)
		gotZipWide, err := safezip.ValidateZipBudget(bytes.NewReader(zipData), int64(len(zipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: math.MaxUint64, MemberBytes: math.MaxUint64, TotalBytes: math.MaxUint64})
		c.Check(err == nil, "zip wide budget: unexpected error: %v", err)
		c.Check(gotZipWide == (safezip.BudgetSummary{Entries: 3, Bytes: 6}),
			"zip wide budget summary: got %+v", gotZipWide)
	})
}

// --- boundaries and failures ------------------------------------------------

func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		tarData := docTarBytes()
		zipData := docZipBytes()

		// A zero budget accepts zero consumption only: an empty archive.
		gotTarEmpty, err := safetar.ValidateTarBudget(bytes.NewReader(emptyTarBytes()), safetar.MaximumSecurityMode,
			safetar.Budget{})
		c.Check(err == nil, "tar zero budget empty: unexpected error: %v", err)
		c.Check(gotTarEmpty == (safetar.BudgetSummary{}), "tar zero budget empty summary: got %+v", gotTarEmpty)

		gotZipEmpty, err := safezip.ValidateZipBudget(bytes.NewReader(emptyZipBytes()), int64(len(emptyZipBytes())),
			safezip.MaximumSecurityMode, safezip.Budget{})
		c.Check(err == nil, "zip zero budget empty: unexpected error: %v", err)
		c.Check(gotZipEmpty == (safezip.BudgetSummary{}), "zip zero budget empty summary: got %+v", gotZipEmpty)

		// A zero-byte member consumes an entry but no bytes, so it fits a zero byte limit.
		zeroTar := makeTar(tarEntry{name: "empty.txt", mode: 0644, size: 0})
		gotTarZero, err := safetar.ValidateTarBudget(bytes.NewReader(zeroTar), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 1, MemberBytes: 0, TotalBytes: 0})
		c.Check(err == nil, "tar zero-byte member: unexpected error: %v", err)
		c.Check(gotTarZero == (safetar.BudgetSummary{Entries: 1, Bytes: 0}),
			"tar zero-byte member summary: got %+v", gotTarZero)

		zeroZipData := makeZip(zipEntry{name: "empty.txt", body: ""})
		gotZipZero, err := safezip.ValidateZipBudget(bytes.NewReader(zeroZipData), int64(len(zeroZipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 1, MemberBytes: 0, TotalBytes: 0})
		c.Check(err == nil, "zip zero-byte member: unexpected error: %v", err)
		c.Check(gotZipZero == (safezip.BudgetSummary{Entries: 1, Bytes: 0}),
			"zip zero-byte member summary: got %+v", gotZipZero)

		// A zero entry limit rejects any member at all.
		gotTarNoEntry, err := safetar.ValidateTarBudget(bytes.NewReader(zeroTar), safetar.MaximumSecurityMode,
			safetar.Budget{})
		c.Check(errors.Is(err, safetar.ErrBudgetExceeded), "tar zero entry budget: got %v", err)
		c.Check(gotTarNoEntry == (safetar.BudgetSummary{}), "tar zero entry summary: got %+v", gotTarNoEntry)

		// The last entry is the one that breaks the entry limit; nothing is settled.
		gotTarLastEntry, err := safetar.ValidateTarBudget(bytes.NewReader(tarData), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 2, MemberBytes: 3, TotalBytes: 6})
		c.Check(errors.Is(err, safetar.ErrBudgetExceeded), "tar last-entry limit: got %v", err)
		c.Check(gotTarLastEntry == (safetar.BudgetSummary{}), "tar last-entry summary: got %+v", gotTarLastEntry)

		gotZipLastEntry, err := safezip.ValidateZipBudget(bytes.NewReader(zipData), int64(len(zipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 2, MemberBytes: 3, TotalBytes: 6})
		c.Check(errors.Is(err, safezip.ErrBudgetExceeded), "zip last-entry limit: got %v", err)
		c.Check(gotZipLastEntry == (safezip.BudgetSummary{}), "zip last-entry summary: got %+v", gotZipLastEntry)

		// A single member larger than the member limit is rejected atomically.
		gotTarMember, err := safetar.ValidateTarBudget(bytes.NewReader(tarData), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 3, MemberBytes: 2, TotalBytes: 6})
		c.Check(errors.Is(err, safetar.ErrBudgetExceeded), "tar member limit: got %v", err)
		c.Check(gotTarMember == (safetar.BudgetSummary{}), "tar member limit summary: got %+v", gotTarMember)

		gotZipMember, err := safezip.ValidateZipBudget(bytes.NewReader(zipData), int64(len(zipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 3, MemberBytes: 2, TotalBytes: 6})
		c.Check(errors.Is(err, safezip.ErrBudgetExceeded), "zip member limit: got %v", err)
		c.Check(gotZipMember == (safezip.BudgetSummary{}), "zip member limit summary: got %+v", gotZipMember)

		// The cumulative total, one byte short, is rejected atomically.
		gotTarTotal, err := safetar.ValidateTarBudget(bytes.NewReader(tarData), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 5})
		c.Check(errors.Is(err, safetar.ErrBudgetExceeded), "tar total limit: got %v", err)
		c.Check(gotTarTotal == (safetar.BudgetSummary{}), "tar total limit summary: got %+v", gotTarTotal)

		gotZipTotal, err := safezip.ValidateZipBudget(bytes.NewReader(zipData), int64(len(zipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 5})
		c.Check(errors.Is(err, safezip.ErrBudgetExceeded), "zip total limit: got %v", err)
		c.Check(gotZipTotal == (safezip.BudgetSummary{}), "zip total limit summary: got %+v", gotZipTotal)

		// A zero total limit must fail, not wrap around to a huge allowance.
		gotTarWrap, err := safetar.ValidateTarBudget(bytes.NewReader(tarData), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 0})
		c.Check(errors.Is(err, safetar.ErrBudgetExceeded), "tar wraparound total: got %v", err)
		c.Check(gotTarWrap == (safetar.BudgetSummary{}), "tar wraparound summary: got %+v", gotTarWrap)

		gotZipWrap, err := safezip.ValidateZipBudget(bytes.NewReader(zipData), int64(len(zipData)),
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 0})
		c.Check(errors.Is(err, safezip.ErrBudgetExceeded), "zip wraparound total: got %v", err)
		c.Check(gotZipWrap == (safezip.BudgetSummary{}), "zip wraparound summary: got %+v", gotZipWrap)

		// TAR: an unfinished last member is an ordinary read error, not a budget
		// violation, and yields no settlement. Cut inside the final member's
		// body, which declares 3 bytes, after only 2 have been supplied:
		// len - (closing blocks) - (one body block) + 2.
		truncated := tarData[:len(tarData)-2*512+2]
		gotTarShort, err := safetar.ValidateTarBudget(bytes.NewReader(truncated), safetar.MaximumSecurityMode,
			safetar.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 6})
		c.Check(err != nil, "tar truncated: expected an error")
		c.Check(!errors.Is(err, safetar.ErrBudgetExceeded), "tar truncated: reported as budget error: %v", err)
		c.Check(errors.Is(err, io.ErrUnexpectedEOF), "tar truncated: got %v", err)
		c.Check(gotTarShort == (safetar.BudgetSummary{}), "tar truncated summary: got %+v", gotTarShort)

		// ZIP: an ordinary I/O error while reading metadata is not a budget error.
		sentinel := errors.New("disk read failure")
		gotZipIO, err := safezip.ValidateZipBudget(failingReaderAt{err: sentinel}, 1024,
			safezip.MaximumSecurityMode, safezip.Budget{Entries: 1, MemberBytes: 1, TotalBytes: 1})
		c.Check(err != nil, "zip io error: expected an error")
		c.Check(!errors.Is(err, safezip.ErrBudgetExceeded), "zip io error: reported as budget error: %v", err)
		c.Check(gotZipIO == (safezip.BudgetSummary{}), "zip io error summary: got %+v", gotZipIO)

		// ZIP: an invalid size is an ordinary argument error, not a budget error.
		gotZipSize, err := safezip.ValidateZipBudget(bytes.NewReader(zipData), -1,
			safezip.MaximumSecurityMode, safezip.Budget{})
		c.Check(err != nil, "zip negative size: expected an error")
		c.Check(!errors.Is(err, safezip.ErrBudgetExceeded), "zip negative size: reported as budget error: %v", err)
		c.Check(gotZipSize == (safezip.BudgetSummary{}), "zip negative size summary: got %+v", gotZipSize)
	})
}
