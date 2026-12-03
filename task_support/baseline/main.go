package main
import("fmt";"net/http/httptest";"github.com/gorilla/sessions")
func main(){s:=sessions.NewCookieStore([]byte("01234567890123456789012345678901"));r:=httptest.NewRequest("GET","/",nil);v,e:=s.Get(r,"a");if e!=nil{panic(e)};v.AddFlash("notice");if len(v.Flashes())!=1||len(v.Flashes())!=0{panic("flash semantics")};v.Values["ok"]="yes";w:=httptest.NewRecorder();if e=v.Save(r,w);e!=nil||len(w.Result().Cookies())!=1{panic("cookie write")};v.Values["bad"]=make(chan int);if e=v.Save(r,httptest.NewRecorder());e==nil{panic("expected gob error")};fmt.Println("SESSIONS_SOURCE_BASELINE_OK")}
