package task_support

import (
 "context"
 "encoding/json"
 "net"
 "sync"
 "testing"
 "time"
 "github.com/pojntfx/panrpc/go/pkg/rpc"
)

type jobService struct { mu sync.Mutex; saved func(context.Context, int) (int,error) }
func(s *jobService) Submit(ctx context.Context, cb func(context.Context,int)(int,error))(int,error) {
 v,err:=cb(ctx,7); if err!=nil{return 0,err}; s.mu.Lock(); s.saved=cb; s.mu.Unlock(); return v,nil
}
func(s *jobService) Push(ctx context.Context,v int)(int,error){s.mu.Lock(); cb:=s.saved; s.mu.Unlock(); return cb(ctx,v)}
func(s *jobService) Double(ctx context.Context,v int)(int,error){return v*2,nil}
type jobRemote struct {
 Submit func(context.Context,func(context.Context,int)(int,error))(int,error)
 Push func(context.Context,int)(int,error)
 Double func(context.Context,int)(int,error)
}
func TestBaseline(t *testing.T){
 ctx,cancel:=context.WithTimeout(context.Background(),5*time.Second); defer cancel()
 left,right:=net.Pipe(); defer left.Close(); defer right.Close()
 ready:=make(chan struct{},2); hooks:=&rpc.RegistryHooks{OnClientConnect:func(string){ready<-struct{}{}}}
 client:=rpc.NewRegistry[jobRemote,json.RawMessage](struct{}{},hooks)
 server:=rpc.NewRegistry[struct{},json.RawMessage](&jobService{},hooks)
 marshal:=func(v any)(json.RawMessage,error){return json.Marshal(v)}
 unmarshal:=func(v json.RawMessage,p any)error{return json.Unmarshal(v,p)}
 done:=make(chan error,2)
 linkClient:=func(){var mu sync.Mutex; enc,dec:=json.NewEncoder(left),json.NewDecoder(left); done<-client.LinkStream(ctx,func(v rpc.Message[json.RawMessage])error{mu.Lock(); defer mu.Unlock();return enc.Encode(v)},func(v *rpc.Message[json.RawMessage])error{return dec.Decode(v)},marshal,unmarshal,nil)}
 linkServer:=func(){var mu sync.Mutex; enc,dec:=json.NewEncoder(right),json.NewDecoder(right); done<-server.LinkStream(ctx,func(v rpc.Message[json.RawMessage])error{mu.Lock();defer mu.Unlock();return enc.Encode(v)},func(v *rpc.Message[json.RawMessage])error{return dec.Decode(v)},marshal,unmarshal,nil)}
 go linkClient(); go linkServer()
 for n:=0;n<2;n++{select{case <-ready:case <-ctx.Done():t.Fatal(ctx.Err())}}
 var remote jobRemote
 if err:=client.ForRemotes(func(_ string,r jobRemote)error{remote=r;return nil});err!=nil{t.Fatal(err)}
 v,err:=remote.Double(ctx,6);if err!=nil||v!=12{t.Fatalf("unary got %v %v",v,err)}
 calls:=0
 v,err=remote.Submit(ctx,func(_ context.Context,x int)(int,error){calls++;return x+1,nil})
 if err!=nil||v!=8||calls!=1{t.Fatalf("callback got %v %v calls=%d",v,err,calls)}
 _,err=remote.Push(ctx,20)
 if err==nil||err.Error()!=rpc.ErrClosureDoesNotExist.Error()||calls!=1{t.Fatalf("existing lifetime witness err=%v calls=%d",err,calls)}
 v,err=remote.Double(ctx,9);if err!=nil||v!=18{t.Fatalf("after rejection got %v %v",v,err)}
 t.Log("BASELINE unary=12 callback=8 expired=closure_does_not_exist connection_still_usable=18")
 cancel();left.Close();right.Close()
 for n:=0;n<2;n++{select{case <-done:case <-time.After(time.Second):t.Fatal("link did not stop")}}
}
