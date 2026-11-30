package main
import (
    "fmt"
    "github.com/tidwall/gjson"
    "github.com/ossf/osv-schema/tools/osv-linter/internal/checks"
)
func main() {
    record := gjson.Parse(`{"id":"LOCAL-01","published":"2025-01-01T00:00:00Z","modified":"2025-01-02T00:00:00Z"}`)
    bad := gjson.Parse(`{"id":"LOCAL-02","published":"2025-01-04T00:00:00Z","modified":"2025-01-02T00:00:00Z"}`)
    if len(checks.TimestampOrderCheck(&record, nil)) != 0 || len(checks.TimestampOrderCheck(&bad, nil)) != 1 {
       panic("record timestamps")
    }
    fmt.Println("OSV published/modified ordering checked on local example")
}
