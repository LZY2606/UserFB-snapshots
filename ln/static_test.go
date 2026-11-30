package ln
import("testing"; "math"; "strings"; "encoding/xml"; "fmt")
type staticWire struct { p Paths }
func (w *staticWire) Compile() {}
func (w *staticWire) BoundingBox() Box { return w.p.BoundingBox() }
func (w *staticWire) Contains(v Vector, f float64) bool {return false}
func (w *staticWire) Intersect(r Ray) Hit {return NoHit}
func (w *staticWire) Paths() Paths {return w.p}
func TestStaticProduction(t *testing.T) {
 s:=Scene{}; s.Add(NewCube(Vector{-.5,-.5,-.5},Vector{.5,.5,.5})); s.Compile()
 h:=s.Intersect(Ray{Vector{0,0,3}, Vector{0,0,-1}})
 if !h.Ok() || math.Abs(h.T-2.5)>1e-12 { t.Fatalf("hit: %+v",h) }
 if s.Visible(Vector{0,0,3},Vector{0,0,0}) {t.Fatal("solid occlusion missing")}
 if !s.Visible(Vector{0,0,3},Vector{1,0,0}) {t.Fatal("clear point blocked")}
 t.Logf("STATIC_HIT distance=%.9f hidden=true clear=true",h.T)
 w:=Scene{};w.Add(&staticWire{Paths{{{-0.8,0,.5},{.8,0,.5}},{{0,-.8,0},{0,.8,0}}}})
 out:=w.RenderWithMatrix(Identity(),Vector{0,0,3},100,100,0)
 if len(out)!=2 || len(out[0])!=2 || math.Abs(out[0][0].X-10)>1e-10 || math.Abs(out[0][1].X-90)>1e-10 {t.Fatalf("paths: %+v",out)}
 svg:=out.ToSVG(100,100); dec:=xml.NewDecoder(strings.NewReader(svg)); n:=0
 for {token,e:=dec.Token();if e!=nil {break};if el,ok:=token.(xml.StartElement);ok&&el.Name.Local=="polyline"{n++}}
 if n!=2 || strings.Contains(svg,"stroke-dasharray") {t.Fatalf("svg paths=%d",n)}
 t.Log("STATIC_CROSSING horizontal=[10,90] y=50 paths=2 no_style=true")
 cube:=s.Render(Vector{3,3,3},Vector{},Vector{0,0,1},100,100,60,.1,20,.05)
 if len(cube)==0 {t.Fatal("empty cube view")}
 for _,p:=range cube {for _,v:=range p {if math.IsNaN(v.X)||math.IsInf(v.X,0)||v.X<0||v.X>100||v.Y<0||v.Y>100 {t.Fatal("invalid projection")}}}
 t.Log(fmt.Sprintf("STATIC_RENDER paths=%d svg_polylines=%d",len(cube),strings.Count(cube.ToSVG(100,100),"<polyline")))
}
