package sessions

import (
 "bytes"
 "fmt"
 "net/http"
 "net/http/httptest"
 "reflect"
 "testing"
 "time"
)

func TestSourceBaseline(t *testing.T) {
 oldKey:=bytes.Repeat([]byte{17},32)
 newKey:=bytes.Repeat([]byte{34},32)
 original:=New(oldKey)
 original.Lifetime=30*time.Minute
 create:=httptest.NewRecorder()
 original.Enable(http.HandlerFunc(func(w http.ResponseWriter,r *http.Request){
  original.Put(r,"name","Ada")
  original.Put(r,"data",[]byte{1,2,3})
  w.WriteHeader(201)
  fmt.Fprint(w,"created")
 })).ServeHTTP(create,httptest.NewRequest("GET","/",nil))
 if create.Code!=201||create.Body.String()!="created" {t.Fatal("production create failed")}
 cookies:=create.Result().Cookies()
 if len(cookies)!=1||cookies[0].Value=="" {t.Fatal("missing original cookie")}
 cookie:=cookies[0]
 rotated:=New(newKey,oldKey)
 request:=func(handler http.HandlerFunc)*httptest.ResponseRecorder{
  req:=httptest.NewRequest("GET","/",nil);req.AddCookie(cookie)
  rr:=httptest.NewRecorder();rotated.Enable(handler).ServeHTTP(rr,req);return rr
 }
 read:=request(func(w http.ResponseWriter,r *http.Request){fmt.Fprint(w,rotated.GetString(r,"name"))})
 if read.Body.String()!="Ada" {t.Fatal("static old-key compatibility failed")}
 if len(read.Result().Cookies())!=0 {t.Fatal("baseline unexpectedly reissues read-only old cookie")}
 changed:=request(func(w http.ResponseWriter,r *http.Request){
  b:=rotated.GetBytes(r,"data");b[0]=9;rotated.Put(r,"name","Grace");fmt.Fprint(w,"edited")
 })
 if changed.Code!=200||len(changed.Result().Cookies())!=1 {t.Fatal("modified response not saved")}
 cc:=&cache{};var primary [32]byte;copy(primary[:],newKey)
 if err:=cc.decode(changed.Result().Cookies()[0].Value,[][32]byte{primary});err!=nil {t.Fatal(err)}
 if cc.Data["name"]!="Grace"||cc.Data["data"].([]byte)[0]!=9 {t.Fatal("modified production data wrong")}
 old:=&cache{};var prior [32]byte;copy(prior[:],oldKey)
 if err:=old.decode(cookie.Value,[][32]byte{prior});err!=nil {t.Fatal(err)}
 if !old.Expiry.Equal(cc.Expiry) {t.Fatal("save changed absolute expiry")}
 independent:=request(func(w http.ResponseWriter,r *http.Request){fmt.Fprint(w,rotated.GetBytes(r,"data")[0])})
 if independent.Body.String()!="1" {t.Fatal("request maps or nested byte slices leaked")}
 if _,ok:=reflect.TypeOf(rotated).MethodByName("RotateKeys");ok {t.Fatal("dynamic API unexpectedly present at source baseline")}
 destroy:=request(func(w http.ResponseWriter,r *http.Request){rotated.Destroy(r);fmt.Fprint(w,"gone")})
 if destroy.Code!=200||len(destroy.Result().Cookies())!=1||destroy.Result().Cookies()[0].MaxAge>=0 {t.Fatal("destroy cookie not expired")}
 t.Log("SOURCE_BASELINE create=201 value=Ada modified=Grace independent=1 expiry_preserved=true read_reissue=false dynamic_rotation=false")
}
