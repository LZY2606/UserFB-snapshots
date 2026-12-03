package main
import (
 "fmt"
 "go.starlark.net/starlark"
)
func require(b bool){if !b{panic("baseline assertion failed")}}
func loader(src map[string]string, counts map[string]int) func(*starlark.Thread,string)(starlark.StringDict,error){
 cache:=map[string]starlark.StringDict{}
 active:=map[string]bool{}
 var load func(*starlark.Thread,string)(starlark.StringDict,error)
 load=func(_ *starlark.Thread,name string)(starlark.StringDict,error){
  if g,ok:=cache[name];ok{return g,nil};if active[name]{return nil,fmt.Errorf("cycle: %s",name)}
  active[name]=true;defer delete(active,name)
  code,ok:=src[name];if !ok{return nil,fmt.Errorf("missing: %s",name)}
  counts[name]++
  thread:=&starlark.Thread{Name:name,Load:load}
  g,err:=starlark.ExecFile(thread,name,code,nil);if err!=nil{return nil,err};cache[name]=g;return g,nil
 };return load
}
func result(g starlark.StringDict) string {v,e:=starlark.Call(&starlark.Thread{Name:"request"},g["handle"],nil,nil);require(e==nil);return v.String()}
func main(){
 src:=map[string]string{"leaf.star":"value=1\nbox=[]", "left.star":"load(\"leaf.star\",base=\"value\")\nvalue=base*2", "right.star":"load(\"leaf.star\",base=\"value\")\nvalue=base*2", "app.star":"load(\"left.star\",left=\"value\")\nload(\"right.star\",right=\"value\")\ndef handle():\n return left+right"}
 counts:=map[string]int{};load:=loader(src,counts);g,e:=load(nil,"app.star");if e!=nil{panic(e)};require(e==nil&&result(g)=="4"&&counts["leaf.star"]==1)
 _,prog,e:=starlark.SourceProgram("app.star",src["app.star"],func(string)bool{return false});require(e==nil&&prog.NumLoads()==2)
 leaf,e:=load(nil,"leaf.star");require(e==nil);require(leaf["box"].(*starlark.List).Append(starlark.None)!=nil)
 src["leaf.star"]="value=2\nbox=[]"
 cached,e:=load(nil,"app.star");require(e==nil&&result(cached)=="4")
 fresh,e:=loader(src,map[string]int{})(nil,"app.star");require(e==nil&&result(fresh)=="8"&&result(g)=="4")
 fmt.Println("STARLARK_BASELINE_OK diamond_leaf=1 cached=4 fresh=8 frozen=true loads=2")
}
