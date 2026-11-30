package main
import("encoding/xml";"fmt";"os";"strings";"io";"strconv";"math")
func main(){if len(os.Args)!=2{panic("SVG path required")};f,e:=os.Open(os.Args[1]);if e!=nil{panic(e)};defer f.Close();d:=xml.NewDecoder(f);n:=0;root:=false
for {tok,e:=d.Token();if e==io.EOF{break};if e!=nil{panic(e)};el,ok:=tok.(xml.StartElement);if !ok{continue};if el.Name.Local=="svg"{root=true};if el.Name.Local=="polyline"{for _,a:=range el.Attr{if a.Name.Local=="points"{v:=strings.Fields(strings.ReplaceAll(a.Value,","," "));if len(v)<4||len(v)%2!=0{panic("empty polyline")};for _,s:=range v{x,e:=strconv.ParseFloat(s,64);if e!=nil||math.IsNaN(x)||math.IsInf(x,0){panic("invalid point")}};n++}}}}
if !root||n==0{panic("no SVG geometry")};fmt.Printf("SVG_CONTENT polylines=%d\n",n)}
