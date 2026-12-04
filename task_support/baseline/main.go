package main

import (
 "fmt"
 "net/http/httptest"
 "reflect"
 "strings"
 routing "github.com/go-ozzo/ozzo-routing/v2"
 "github.com/go-ozzo/ozzo-routing/v2/fault"
)

var checks int
func check(ok bool, message string) { checks++; if !ok { panic(message) } }
func main() {
 r:=routing.New()
 var events []string
 r.Use(func(c *routing.Context) error { events=append(events,"before"); err:=c.Next(); events=append(events,"after"); return err })
 r.Get("/ok/<id>",func(c *routing.Context) error { events=append(events,"route"); check(c.Get("old")==nil,"request data leaked"); c.Set("old",42); return c.Write(c.Param("id")) })
 for _,id:=range []string{"7","9"} {
  events=nil; w:=httptest.NewRecorder(); r.ServeHTTP(w,httptest.NewRequest("GET","/ok/"+id,nil))
  check(w.Code==200,"ok status");check(w.Body.String()==id,"route parameter");check(strings.Join(events,",")=="before,route,after","nested Next order")
 }
 stopped:=false
 r.Get("/abort",func(c *routing.Context)error {c.Abort();return c.WriteWithStatus("early",202)},func(c *routing.Context)error {stopped=true;return nil})
 w:=httptest.NewRecorder();r.ServeHTTP(w,httptest.NewRequest("GET","/abort",nil))
 check(w.Code==202 && w.Body.String()=="early" && !stopped,"Abort path")
 w=httptest.NewRecorder();r.ServeHTTP(w,httptest.NewRequest("GET","/missing",nil));check(w.Code==404,"not found")
 w=httptest.NewRecorder();r.ServeHTTP(w,httptest.NewRequest("POST","/ok/7",nil));check(w.Code==405,"method mismatch");check(strings.Contains(w.Header().Get("Allow"),"GET"),"Allow header")
 r.Get("/bad",func(c *routing.Context)error{return routing.NewHTTPError(422,"invalid")})
 w=httptest.NewRecorder();r.ServeHTTP(w,httptest.NewRequest("GET","/bad",nil));check(w.Code==422 && strings.Contains(w.Body.String(),"invalid"),"router error")
 f:=routing.New();f.Use(fault.ErrorHandler(nil));f.Get("/bad",func(c *routing.Context)error{return routing.NewHTTPError(409,"conflict")})
 w=httptest.NewRecorder();f.ServeHTTP(w,httptest.NewRequest("GET","/bad",nil));check(w.Code==409 && strings.Contains(w.Body.String(),"conflict"),"fault error")
 _,resolve:=reflect.TypeOf(&routing.Context{}).MethodByName("Resolve")
 _,register:=reflect.TypeOf(r).MethodByName("RegisterScoped")
 _,callback:=reflect.TypeOf(*r).FieldByName("ScopeErrorHandler")
 fmt.Printf("GAP scoped_factory=%t error_callback=%t resolve=%t\n",register,callback,resolve)
 fmt.Printf("BASELINE_OK checks=%d\n",checks)
}
