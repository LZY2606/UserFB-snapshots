package main
import (
 "context"
 "fmt"
 "net/http"
 "net/http/httptest"
 "strings"
 "time"
 "github.com/gorilla/websocket"
 melody "github.com/olahol/melody"
)
func must(ok bool,msg string){if !ok{panic(msg)}}
func main(){
 m:=melody.New();m.Config.ConcurrentMessageHandling=true
 entered:=make(chan struct{});release:=make(chan struct{});disconnected:=make(chan struct{},1)
 m.HandleMessage(func(s *melody.Session,b []byte){close(entered);<-release;must(s.Write([]byte("49"))==nil,"accepted handler lost final reply")})
 m.HandleDisconnect(func(*melody.Session){disconnected<-struct{}{}})
 mux:=http.NewServeMux();mux.HandleFunc("/health",func(w http.ResponseWriter,r *http.Request){fmt.Fprint(w,"ok")});mux.HandleFunc("/ws",func(w http.ResponseWriter,r *http.Request){_ = m.HandleRequest(w,r)})
 server:=httptest.NewServer(mux);defer server.Close()
 c,_,e:=websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(server.URL,"http")+"/ws",nil);must(e==nil,"upgrade failed");defer c.Close();_ = c.SetReadDeadline(time.Now().Add(5*time.Second))
 must(c.WriteMessage(websocket.TextMessage,[]byte("7"))==nil,"request failed");<-entered
 ctx,cancel:=context.WithTimeout(context.Background(),5*time.Second);defer cancel();done:=make(chan error,1);go func(){done<-m.Shutdown(ctx)}()
 client:=http.Client{Timeout:time.Second};seen:=false
 for i:=0;i<200&&!seen;i++{r,e:=client.Get(server.URL+"/ws");must(e==nil,"HTTP gate probe failed");seen=r.StatusCode==503;r.Body.Close()}
 must(seen,"shutdown never closed upgrade admission")
 select{case <-done:panic("shutdown completed before accepted callback");default:}
 close(release);typ,b,e:=c.ReadMessage();must(e==nil&&typ==websocket.TextMessage&&string(b)=="49","final calculation reply missing")
 _,_,e=c.ReadMessage();must(websocket.IsCloseError(e,1001),"expected going-away after data")
 must(<-done==nil,"shutdown failed");select{case <-disconnected:default:panic("shutdown returned before disconnect")}
 r,e:=client.Get(server.URL+"/health");must(e==nil&&r.StatusCode==200,"shared HTTP route closed");r.Body.Close()
 must(m.Shutdown(context.Background())==nil,"repeat shutdown changed result")
 fmt.Println("DRAIN_CONSUMER accepted=1 reply=49 close=1001 health=200")
}
