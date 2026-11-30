package main

import (
 "fmt"
 "time"
 "github.com/pion/interceptor/pkg/gcc"
)

func main() {
 e,err:=gcc.NewSendSideBWE(gcc.SendSideBWEPacer(gcc.NewNoOpPacer()),gcc.SendSideBWENow(func()time.Time{return time.Unix(100,0)}))
 if err!=nil {panic(err)}
 if e.ApplicationLimited(){panic("default must be unrestricted")}
 if err=e.SetApplicationLimited(true);err!=nil{panic(err)}
 if !e.ApplicationLimited(){panic("state was not changed")}
 if err=e.SetApplicationLimited(false);err!=nil{panic(err)}
 if e.ApplicationLimited(){panic("state did not clear")}
 if err=e.Close();err!=nil{panic(err)}
 fmt.Println("APPLICATION_API_OK")
}
