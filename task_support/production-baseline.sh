#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
env GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off bash -e -o pipefail <<'TASK_EOF'
cat > "$TMPDIR/cdx-baseline.go" <<'GO'
package main
import (
  "bytes"
  "fmt"
  "strings"
  cdx "github.com/CycloneDX/cyclonedx-go"
)
func main() {
    b := cdx.NewBOM()
    in := strings.NewReader(`{"bomFormat":"CycloneDX","specVersion":"1.6","version":1,"components":[{"type":"library","name":"libdemo","bom-ref":"unit1"}],"vulnerabilities":[{"id":"EXAMPLE-01","affects":[{"ref":"unit1"}],"analysis":{"state":"not_affected","justification":"code_not_present"}}]}`)
    if err := cdx.NewBOMDecoder(in,cdx.BOMFileFormatJSON).Decode(b); err != nil { panic(err) }
    var buf bytes.Buffer
    if err := cdx.NewBOMEncoder(&buf,cdx.BOMFileFormatXML).EncodeVersion(b,cdx.SpecVersion1_6); err != nil { panic(err) }
    c := cdx.NewBOM()
    if err := cdx.NewBOMDecoder(&buf,cdx.BOMFileFormatXML).Decode(c); err != nil { panic(err) }
    if c.Components == nil || c.Vulnerabilities == nil || len(*c.Components)!=1 || len(*c.Vulnerabilities)!=1 { panic("missing fixture fields") }
    v:=(*c.Vulnerabilities)[0]
    if v.ID!="EXAMPLE-01" || v.Affects==nil || (*v.Affects)[0].Ref!="unit1" || v.Analysis==nil || string(v.Analysis.State)!="not_affected" { panic("vulnerability data roundtrip") }
    fmt.Println("TASK_CDX JSON_XML=pass affects=unit1 state=not_affected")
}
GO
go run "$TMPDIR/cdx-baseline.go"
TASK_EOF
