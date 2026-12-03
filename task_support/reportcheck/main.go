package main
import("encoding/json";"fmt";"os")
func main(){
 if len(os.Args)!=2 {panic("report path required")}
 data,err:=os.ReadFile(os.Args[1]);if err!=nil {panic(err)}
 var report struct {ReadResponses int `json:"readResponses"`; SharedOpenCalls int `json:"sharedOpenCalls"`; SharedSealCalls int `json:"sharedSealCalls"`; IsolatedWrites bool `json:"isolatedWrites"`}
 if err=json.Unmarshal(data,&report);err!=nil {panic(err)}
 if report.ReadResponses!=2||report.SharedOpenCalls!=1||report.SharedSealCalls!=1||!report.IsolatedWrites {panic("demo counters differ from documented scenario")}
 fmt.Println("ROTATION_DEMO_OK")
}
