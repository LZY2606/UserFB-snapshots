package main

import (
 "context"
 "encoding/json"
 "fmt"
 "reflect"

 g "github.com/graphql-go/graphql"
 "github.com/graphql-go/graphql/language/parser"
)
var checks int
func check(ok bool, what string) { checks++; if !ok { panic(what) } }
func main() {
 ctx:=context.WithValue(context.Background(), "request", "normal")
 calls:=0
 card:=g.NewObject(g.ObjectConfig{Name:"Card",Fields:g.Fields{
  "title":&g.Field{Type:g.NewNonNull(g.String),Resolve:func(p g.ResolveParams)(interface{},error){calls++;check(p.Context==ctx,"request context identity");check(reflect.DeepEqual(p.Info.Path.AsArray(),[]interface{}{"cards",0,"title"}),"response path");return p.Source.(map[string]interface{})["title"],nil}},
  "detail":&g.Field{Type:g.String},
 }})
 root:=g.NewObject(g.ObjectConfig{Name:"Query",Fields:g.Fields{
  "items":&g.Field{Type:g.NewList(g.NewNonNull(card)),Resolve:func(p g.ResolveParams)(interface{},error){return []interface{}{map[string]interface{}{"title":"One","detail":"D"}},nil}},
  "health":&g.Field{Type:g.String,Resolve:func(p g.ResolveParams)(interface{},error){return "ok",nil}},
 }})
 schema,err:=g.NewSchema(g.SchemaConfig{Query:root});check(err==nil,"schema")
 doc,err:=parser.Parse(parser.ParseParams{Source:`query($with:Boolean!){cards:items{title ...Info} health} fragment Info on Card{detail @include(if:$with)}`});check(err==nil,"parse")
 plan,err:=g.PlanQuery(&schema,doc,"");check(err==nil,"plan")
 p:=g.ExecuteParams{Schema:schema,AST:doc,Context:ctx,Args:map[string]interface{}{"with":true}}
 result:=g.ExecutePlan(plan,p);check(len(result.Errors)==0,"normal errors")
 raw,_:=json.Marshal(result.Data);check(string(raw)==`{"cards":[{"detail":"D","title":"One"}],"health":"ok"}`,"data")
 p.Args["with"]=false
 result2:=g.ExecutePlan(plan,p);raw,_=json.Marshal(result2.Data);check(string(raw)==`{"cards":[{"title":"One"}],"health":"ok"}`,"directive and reusable plan")
 check(calls==2,"field executions")
 fmt.Println("NORMAL_ALIAS_FRAGMENT_PLAN_OK calls=2")
 brokenCard:=g.NewObject(g.ObjectConfig{Name:"BrokenCard",Fields:g.Fields{"title":&g.Field{Type:g.NewNonNull(g.String)}}})
 brokenRoot:=g.NewObject(g.ObjectConfig{Name:"BrokenQuery",Fields:g.Fields{
 "items":&g.Field{Type:g.NewList(g.NewNonNull(brokenCard)),Resolve:func(p g.ResolveParams)(interface{},error){return []interface{}{map[string]interface{}{"title":nil}},nil}},
 "health":&g.Field{Type:g.String,Resolve:func(p g.ResolveParams)(interface{},error){return "ok",nil}},
 }})
 brokenSchema,err:=g.NewSchema(g.SchemaConfig{Query:brokenRoot});check(err==nil,"broken schema")
 broken:=g.Do(g.Params{Schema:brokenSchema,RequestString:`{cards:items{title} health}`})
 raw,_=json.Marshal(broken.Data);check(string(raw)==`{"cards":null,"health":"ok"}`,"nullable ancestor")
 check(len(broken.Errors)==1&&reflect.DeepEqual(broken.Errors[0].Path,[]interface{}{"cards",0,"title"}),"leaf error path")
 fmt.Println("NONNULL_BUBBLE_OK path=cards/0/title health=ok")
 // A blocking resolver cooperates with the existing request-level cancellation.
 entered:=make(chan struct{});observed:=make(chan struct{});req,cancel:=context.WithCancel(context.Background())
 blocked:=g.NewObject(g.ObjectConfig{Name:"WaitQuery",Fields:g.Fields{"wait":&g.Field{Type:g.String,Resolve:func(p g.ResolveParams)(interface{},error){close(entered);<-p.Context.Done();close(observed);return nil,p.Context.Err()}}}})
 waitSchema,err:=g.NewSchema(g.SchemaConfig{Query:blocked});check(err==nil,"wait schema")
 out:=make(chan *g.Result,1)
 go func(){out<-g.Do(g.Params{Schema:waitSchema,RequestString:`{wait}`,Context:req})}()
 <-entered;cancel();r:=<-out;<-observed;check(len(r.Errors)>0,"request cancellation")
 fmt.Println("REQUEST_CANCEL_OK")
 fmt.Printf("BASELINE_OK assertions=%d\n",checks)
}
