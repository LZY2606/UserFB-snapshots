package taskcheck
import "testing"
type Check func(bool,string)
func Run(t *testing.T, fn func(Check)){t.Helper();n:=0;fn(func(ok bool,m string){t.Helper();n++;if !ok{t.Error(m)}});if n<3{t.Errorf("at least 3 checks required")};t.Logf("CHECKS_EXECUTED:%d",n)}
