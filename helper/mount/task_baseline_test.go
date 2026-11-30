package mount

import (
	"io"
	"testing"

	"github.com/go-git/go-billy/v6"
	"github.com/go-git/go-billy/v6/memfs"
)

func TestTaskBaselineMount(t *testing.T) {
	put := func(fs billy.Basic, name, text string) {
		t.Helper()
		f, err := fs.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := io.WriteString(f, text); err != nil {
			t.Fatal(err)
		}
		if err := f.Close(); err != nil {
			t.Fatal(err)
		}
	}
	read := func(fs billy.Basic, name string) string {
		t.Helper()
		f, err := fs.Open(name)
		if err != nil {
			t.Fatal(err)
		}
		defer f.Close()
		b, err := io.ReadAll(f)
		if err != nil {
			t.Fatal(err)
		}
		return string(b)
	}
	workspace, archive := memfs.New(), memfs.New()
	put(archive, "trace", "original")
	m := New(workspace, "/archive", archive)
	put(m, "/work", "scratch")
	if read(m, "/archive/trace") != "original" || read(workspace, "/work") != "scratch" {
		t.Fatal("mount routed incorrectly")
	}
	t.Log("BILLY_BASELINE separate archives and workspace")
}
