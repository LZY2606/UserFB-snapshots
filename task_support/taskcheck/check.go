package taskcheck
import "testing"
type Check func(bool,string)
func Run(t *testing.T, body func(Check)) { t.Helper();n:=0;body(func(ok bool,message string){t.Helper();n++;if !ok{t.Error(message)}});if n<3{t.Errorf("at least three actual checks required, got %d",n)};t.Logf("CHECKS_EXECUTED:%d",n) }
