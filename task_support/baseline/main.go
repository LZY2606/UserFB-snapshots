package main

import (
 "errors"
 "fmt"
 "reflect"
 "time"
 tasks "github.com/madflojo/tasks"
)

var checks int
func check(ok bool, msg string) { checks++; if !ok { panic(msg) } }
func receive[T any](ch <-chan T) T { select {case value:=<-ch:return value;case <-time.After(2*time.Second):panic("callback deadline") } }
func main() {
 s:=tasks.New();defer s.Stop()
 check(errors.Is(s.AddWithID("nil",nil),tasks.ErrNilTask),"nil validation")
 id,err:=s.Add(&tasks.Task{Interval:time.Hour,TaskFunc:func()error{return nil}})
 check(err==nil && len(id)==20,"generated task ID")
 config,err:=s.Lookup(id);check(err==nil && config.Interval==time.Hour,"lookup definition")
 config.Interval=time.Second
 unchanged,err:=s.Lookup(id);check(err==nil && unchanged.Interval==time.Hour,"configuration isolation")
 s.Del(id);_,err=s.Lookup(id);check(errors.Is(err,tasks.ErrTaskNotFound),"deletion")
 ids:=make(chan string,1);handled:=make(chan error,1);want:=errors.New("work failed")
 err=s.AddWithID("mail",&tasks.Task{Interval:time.Millisecond,RunOnce:true,FuncWithTaskContext:func(c tasks.TaskContext)error {ids<-c.ID();return want},ErrFunc:func(e error){handled<-e}})
 check(err==nil,"add contextual task");check(receive(ids)=="mail","context ID");check(errors.Is(receive(handled),want),"error callback identity")
 panics:=make(chan error,1)
 err=s.AddWithID("panic",&tasks.Task{Interval:time.Millisecond,RunOnce:true,TaskFunc:func()error{panic("controlled")},ErrFunc:func(e error){panics<-e}})
 check(err==nil,"add panic task");check(errors.Is(receive(panics),tasks.ErrTaskPanic),"panic recovery")
 _,field:=reflect.TypeOf(tasks.Task{}).FieldByName("Groups")
 _,limit:=reflect.TypeOf(s).MethodByName("SetGroupLimit")
 _,update:=reflect.TypeOf(s).MethodByName("SetTaskGroups")
 fmt.Printf("GAP group_field=%t group_limit=%t group_update=%t\n",field,limit,update)
 fmt.Printf("BASELINE_OK checks=%d\n",checks)
}
