package ln
import("testing";"math";"strings";"fmt")
func TestBaseline(t *testing.T){
 m:=NewMesh([]*Triangle{NewTriangle(Vector{-1,-1,0},Vector{1,-1,0},Vector{0,1,0})})
 m.Compile();h:=m.Intersect(Ray{Vector{0,0,3},Vector{0,0,-1}})
 if math.Abs(h.T-3)>1e-12||len(m.Paths())!=3{t.Fatal(h,len(m.Paths()))}
 scene:=Scene{};scene.Add(m)
 paths:=scene.Render(Vector{0,0,3},Vector{0,0,0},Vector{0,1,0},128,128,50,.1,10,.025)
 if len(paths)==0{t.Fatal("empty production render")}
 n:=0;for _,p:=range paths{for _,v:=range p{if math.IsNaN(v.X)||math.IsInf(v.X,0)||v.X<0||v.X>128||v.Y<0||v.Y>128{t.Fatal(v)};n++}}
 svg:=paths.ToSVG(128,128);if !strings.Contains(svg,"<polyline")||n<6{t.Fatal(svg,n)}
 fmt.Printf("UPSTREAM_LN hit_t=%.1f mesh_edges=3 render_paths=%d points=%d SVG=1\n",h.T,len(paths),n)
}
