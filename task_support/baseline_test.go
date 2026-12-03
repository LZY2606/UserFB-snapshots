package task_support

import (
  "bytes"
  "context"
  "encoding/json"
  "mime/multipart"
  "net/http/httptest"
  "net/url"
  "strings"
  "testing"
  "github.com/graphql-go/graphql"
  "github.com/graphql-go/handler"
)

type contextKey struct{}

func TestProductionBaseline(t *testing.T) {
  calls, callbacks := 0, 0
  schema, err := graphql.NewSchema(graphql.SchemaConfig{Query: graphql.NewObject(graphql.ObjectConfig{Name:"Query", Fields: graphql.Fields{
    "plus": &graphql.Field{Type:graphql.Int, Args:graphql.FieldConfigArgument{"x":&graphql.ArgumentConfig{Type:graphql.NewNonNull(graphql.Int)}}, Resolve:func(p graphql.ResolveParams)(interface{},error){calls++; return p.Args["x"].(int)+1,nil}},
    "marker": &graphql.Field{Type:graphql.Int, Resolve:func(p graphql.ResolveParams)(interface{},error){return p.Context.Value(contextKey{}).(int),nil}},
  }})})
  if err != nil {t.Fatal(err)}
  h := handler.New(&handler.Config{Schema:&schema, ResultCallbackFn:func(_ context.Context,p *graphql.Params,r *graphql.Result, body []byte){callbacks++; if p.RequestString == "" || len(body)==0 || len(r.Errors)>0 {t.Error("bad callback state")}}})
  query := "query B($x:Int!){ plus(x:$x) }"
  body, _ := json.Marshal(map[string]interface{}{"query":query,"variables":map[string]int{"x":41}})
  form := url.Values{"query":{query},"variables":{"{\"x\":41}"}}
  for _, scenario := range []struct{method, target, contentType, body string}{
    {"POST","/graphql","application/json",string(body)},
    {"POST","/graphql","application/x-www-form-urlencoded",form.Encode()},
    {"GET","/graphql?"+form.Encode(),"",""},
  } {
    req:=httptest.NewRequest(scenario.method,scenario.target,strings.NewReader(scenario.body)); req.Header.Set("Content-Type",scenario.contentType)
    rec:=httptest.NewRecorder(); h.ServeHTTP(rec,req)
    if rec.Code != 200 || !strings.Contains(rec.Body.String(),"\"plus\":42") {t.Fatalf("normal route: %d %s",rec.Code,rec.Body.String())}
  }
  ctx:=context.WithValue(context.Background(),contextKey{},73)
  req:=httptest.NewRequest("GET","/graphql?query=%7Bmarker%7D",nil);rec:=httptest.NewRecorder();h.ContextHandler(ctx,rec,req)
  if !strings.Contains(rec.Body.String(),"\"marker\":73") || callbacks!=4 || calls!=3 {t.Fatalf("context/callback: %s %d %d",rec.Body.String(),callbacks,calls)}
  var multipartBody bytes.Buffer
  writer:=multipart.NewWriter(&multipartBody)
  uploadOps,_:=json.Marshal(map[string]interface{}{"query":query,"variables":map[string]interface{}{"x":41,"file":nil}})
  writer.WriteField("operations",string(uploadOps));writer.WriteField("map","{\"f\":[\"variables.file\"]}")
  part,_:=writer.CreateFormFile("f","sample.txt");part.Write([]byte("sample"));writer.Close()
  req=httptest.NewRequest("POST","/graphql",bytes.NewReader(multipartBody.Bytes()));req.Header.Set("Content-Type",writer.FormDataContentType())
  opts:=handler.NewRequestOptions(req)
  if opts.Query!="" || calls!=3 {t.Fatal("unexpected existing multipart execution")}
  req=httptest.NewRequest("POST","/graphql",bytes.NewReader(multipartBody.Bytes()));req.Header.Set("Content-Type",writer.FormDataContentType())
  gapHandler:=handler.New(&handler.Config{Schema:&schema});rec=httptest.NewRecorder();gapHandler.ServeHTTP(rec,req)
  if rec.Code!=200 || !strings.Contains(rec.Body.String(),"errors") || calls!=3 {t.Fatalf("multipart starting point: %d %s",rec.Code,rec.Body.String())}
  t.Log("GRAPHQL_HANDLER_BASELINE_OK json=42 form=42 get=42 explicit_context=73 callbacks=4 multipart_unhandled=true")
}
