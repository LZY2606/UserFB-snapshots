package stateless_test
import("context";"testing";"reflect";"github.com/qmuntal/stateless")
func TestWorkflowBaseline(t *testing.T){
 var log []string;sm:=stateless.NewStateMachine("idle")
 sm.Configure("idle").Permit("start","work")
 sm.Configure("work").InitialTransition("edit").OnEntry(func(context.Context,...any)error{log=append(log,"enter-work");return nil})
 sm.Configure("edit").SubstateOf("work").Permit("save","saved").OnEntry(func(context.Context,...any)error{log=append(log,"enter-edit");return nil}).OnExit(func(context.Context,...any)error{log=append(log,"exit-edit");return nil})
 sm.Configure("saved").SubstateOf("work").OnEntry(func(context.Context,...any)error{log=append(log,"enter-saved");return nil})
 if err:=sm.Fire("start");err!=nil{t.Fatal(err)};if sm.MustState()!="edit"{t.Fatal("initial leaf")};ok,err:=sm.IsInState("work");if err!=nil||!ok{t.Fatal("ancestor membership")}
 if err:=sm.Fire("save");err!=nil{t.Fatal(err)};if sm.MustState()!="saved"{t.Fatal("sibling destination")}
 if !reflect.DeepEqual(log,[]string{"enter-work","enter-edit","exit-edit","enter-saved"}){t.Fatal(log)}
 queued:=stateless.NewStateMachine("a");queued.Configure("a").Permit("go","b");queued.Configure("b").OnEntry(func(context.Context,...any)error{return queued.Fire("next")}).Permit("next","c")
 if err:=queued.Fire("go");err!=nil{t.Fatal(err)};if queued.MustState()!="c"{t.Fatal("existing queued reentry")}
 t.Log("production initial descent, ancestor query, sibling lifecycle and queued Fire checked")
}
