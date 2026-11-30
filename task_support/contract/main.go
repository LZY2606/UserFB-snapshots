package main

import (
	archivetar "archive/tar"
	archivezip "archive/zip"
	"bytes"
	"errors"
	"fmt"
	safetar "github.com/google/safearchive/tar"
	safezip "github.com/google/safearchive/zip"
	"io"
)

func must(ok bool, label string) {
	if !ok {
		panic("archive budget: " + label)
	}
}
func tarBytes() []byte {
	var out bytes.Buffer
	w := archivetar.NewWriter(&out)
	must(w.WriteHeader(&archivetar.Header{Name: "doc/", Typeflag: archivetar.TypeDir, Mode: 0755}) == nil, "tar fixture dir")
	for _, name := range []string{"doc/a.txt", "doc/b.txt"} {
		must(w.WriteHeader(&archivetar.Header{Name: name, Typeflag: archivetar.TypeReg, Mode: 0644, Size: 3}) == nil, "tar fixture header")
		_, e := io.WriteString(w, "doc")
		must(e == nil, "tar fixture body")
	}
	must(w.Close() == nil, "tar fixture close")
	return out.Bytes()
}
func zipBytes() []byte {
	var out bytes.Buffer
	w := archivezip.NewWriter(&out)
	_, e := w.Create("doc/")
	must(e == nil, "zip fixture dir")
	for _, name := range []string{"doc/a.txt", "doc/b.txt"} {
		f, e := w.Create(name)
		must(e == nil, "zip fixture header")
		_, e = io.WriteString(f, "doc")
		must(e == nil, "zip fixture body")
	}
	must(w.Close() == nil, "zip fixture close")
	return out.Bytes()
}
func main() {
	tarInput, zipInput := tarBytes(), zipBytes()
	ts, e := safetar.ValidateTarBudget(bytes.NewReader(tarInput), safetar.MaximumSecurityMode,
		safetar.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 6})
	must(e == nil && ts.Entries == 3 && ts.Bytes == 6, "TAR normal settlement")
	zs, e := safezip.ValidateZipBudget(bytes.NewReader(zipInput), int64(len(zipInput)), safezip.MaximumSecurityMode,
		safezip.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 6})
	must(e == nil && zs.Entries == 3 && zs.Bytes == 6, "ZIP normal settlement")
	ts, e = safetar.ValidateTarBudget(bytes.NewReader(tarInput), safetar.MaximumSecurityMode,
		safetar.Budget{Entries: 3, MemberBytes: 3, TotalBytes: 5})
	must(errors.Is(e, safetar.ErrBudgetExceeded) && ts == (safetar.BudgetSummary{}), "TAR limit and atomic summary")
	zs, e = safezip.ValidateZipBudget(bytes.NewReader(zipInput), int64(len(zipInput)), safezip.MaximumSecurityMode,
		safezip.Budget{Entries: 2, MemberBytes: 3, TotalBytes: 6})
	must(errors.Is(e, safezip.ErrBudgetExceeded) && zs == (safezip.BudgetSummary{}), "ZIP entry limit and atomic summary")
	fmt.Println("ARCHIVE_POLICY normal and limit bound")
}
