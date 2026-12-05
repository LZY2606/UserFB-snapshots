#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
env GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off bash -e -o pipefail <<'TASK_EOF'
cat > "$TMPDIR/safeopen-baseline.go" <<'GO'
package main
import (
  "fmt"
  "os"
  "path/filepath"
  "io"
  safe "github.com/google/safeopen"
)
func main() {
   p,err:=os.MkdirTemp("","task-safeopen")
   if err!=nil { panic(err) }; defer os.RemoveAll(p)
   if err:=os.Mkdir(filepath.Join(p,"d"),0700); err!=nil { panic(err) }
   if err:=os.WriteFile(filepath.Join(p,"d","record.txt"),[]byte("normal"),0600); err!=nil { panic(err) }
   f,err:=safe.OpenBeneath(p,"d/record.txt")
   if err!=nil { panic(err) }
   b,err:=io.ReadAll(f)
   ce:=f.Close()
   if err!=nil || ce!=nil || string(b)!="normal" { panic("reading fixture failed") }
   fmt.Println("TASK_SAFEOPEN root=temporary nested_regular_file=pass")
}
GO
GOFLAGS=-mod=vendor go run "$TMPDIR/safeopen-baseline.go"
TASK_EOF
