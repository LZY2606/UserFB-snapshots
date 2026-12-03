package melody

import (
 "errors"
 "net/http"
 "net/http/httptest"
 "strconv"
 "strings"
 "testing"
 "time"
 "github.com/gorilla/websocket"
)

func sourceTake[T any](t *testing.T, ch <-chan T) T {
 t.Helper()
 select {case v:=<-ch:return v;case <-time.After(3*time.Second):t.Fatal("synchronization timed out");var zero T;return zero}
}
func sourceURL(s *httptest.Server)string{return "ws"+strings.TrimPrefix(s.URL,"http")+"/ws"}
func TestSourceBaselineProduction(t *testing.T){
 m:=New(); disconnected:=make(chan struct{},1)
 m.HandleDisconnect(func(*Session){disconnected<-struct{}{}})
 m.HandleMessage(func(s *Session,b []byte){n,e:=strconv.Atoi(string(b));if e!=nil{return};_ = s.Write([]byte(strconv.Itoa(n*n)))})
 m.HandleMessageBinary(func(s *Session,b []byte){if len(b)==1{_ = s.WriteBinary([]byte{b[0]*b[0]})}})
 server:=httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter,r *http.Request){_ = m.HandleRequestWithKeys(w,r,map[string]any{"purpose":"calculation"})}));defer server.Close()
 c,_,e:=websocket.DefaultDialer.Dial(sourceURL(server),nil);if e!=nil{t.Fatal(e)};defer c.Close();_ = c.SetReadDeadline(time.Now().Add(3*time.Second))
 if e=c.WriteMessage(websocket.TextMessage,[]byte("7"));e!=nil{t.Fatal(e)}
 typ,b,e:=c.ReadMessage();if e!=nil||typ!=websocket.TextMessage||string(b)!="49"{t.Fatalf("text: %d %q %v",typ,b,e)}
 if e=c.WriteMessage(websocket.BinaryMessage,[]byte{9});e!=nil{t.Fatal(e)}
 typ,b,e=c.ReadMessage();if e!=nil||typ!=websocket.BinaryMessage||len(b)!=1||b[0]!=81{t.Fatalf("binary: %d %v %v",typ,b,e)}
 if m.Len()!=1{t.Fatalf("sessions=%d",m.Len())}
 c.Close();sourceTake(t,disconnected);t.Log("BASELINE text=49 binary=81 sessions=1")
}
func TestSourceBaselineAcceptedClose(t *testing.T){
 m:=New();m.Config.ConcurrentMessageHandling=true
 entered:=make(chan struct{});release:=make(chan struct{});result:=make(chan error,1);disconnected:=make(chan struct{},1)
 m.HandleMessage(func(s *Session,b []byte){close(entered);<-release;result<-s.Write([]byte("49"))})
 m.HandleDisconnect(func(*Session){disconnected<-struct{}{}})
 server:=httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter,r *http.Request){_ = m.HandleRequest(w,r)}));defer server.Close()
 c,_,e:=websocket.DefaultDialer.Dial(sourceURL(server),nil);if e!=nil{t.Fatal(e)};defer c.Close();_ = c.SetReadDeadline(time.Now().Add(3*time.Second))
 if e=c.WriteMessage(websocket.TextMessage,[]byte("7"));e!=nil{t.Fatal(e)};sourceTake(t,entered)
 if e=m.Close();e!=nil{t.Fatal(e)}
 if _,_,e=c.ReadMessage();e==nil{t.Fatal("Close must terminate client")};sourceTake(t,disconnected)
 close(release);if e=sourceTake(t,result);!errors.Is(e,ErrSessionClosed){t.Fatalf("late reply error=%v",e)}
 t.Log("BASELINE close-returned-before-handler=true final-reply=ErrSessionClosed")
}
func TestSourceBaselineUpgradeGap(t *testing.T){
 m:=New();entered:=make(chan struct{});release:=make(chan struct{});connected:=make(chan struct{},1);disconnected:=make(chan struct{},1)
 m.Upgrader.CheckOrigin=func(*http.Request)bool{close(entered);<-release;return true}
 m.HandleConnect(func(*Session){connected<-struct{}{}});m.HandleDisconnect(func(*Session){disconnected<-struct{}{}})
 server:=httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter,r *http.Request){_ = m.HandleRequest(w,r)}));defer server.Close()
 type dialResult struct{c *websocket.Conn;e error};dial:=make(chan dialResult,1)
 go func(){c,_,e:=websocket.DefaultDialer.Dial(sourceURL(server),nil);dial<-dialResult{c,e}}()
 sourceTake(t,entered);if e:=m.Close();e!=nil{t.Fatal(e)};close(release)
 r:=sourceTake(t,dial);if r.e!=nil{t.Fatal(r.e)};defer r.c.Close();sourceTake(t,connected)
 if !m.hub.closed()||m.hub.len()!=1{t.Fatal("expected late upgrade registered after closed hub")}
 r.c.Close();sourceTake(t,disconnected)
 t.Log("BASELINE upgrade-past-close=101 late-session=1")
}
