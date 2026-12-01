package effects
import (
 "math"
 "testing"
 "github.com/gopxl/beep/v2"
)
func TestPinnedEqualizerPCM(t *testing.T) {
 f := beep.StreamerFunc(func(buf [][2]float64)(int,bool) {
   for i := range buf {buf[i][0]=.25;buf[i][1]=-.5}
   return len(buf),true
 })
 eq := NewEqualizer(f,48000,StereoEqualizerSections{})
 out:=make([][2]float64,4)
 if n,ok:=eq.Stream(out); n!=4 || !ok {t.Fatalf("n=%d ok=%t",n,ok)}
 for _,v:=range out { if math.Abs(v[0]-.25)>1e-12 || math.Abs(v[1]+.5)>1e-12 {t.Fatalf("%v",v)} }
}
