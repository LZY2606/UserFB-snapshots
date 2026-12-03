package taskcheck
import "testing"
// Check records assertions for the executable example's regression groups.
func Check(t *testing.T, ok bool, message string){t.Helper();if !ok{t.Fatal(message)};t.Log("SHUTDOWN_CHECK",t.Name())}
