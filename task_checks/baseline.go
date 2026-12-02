package main
import (
 "fmt"
 "strings"
 cfg "github.com/kevinburke/ssh_config"
)
func main() {
 config, err := cfg.Decode(strings.NewReader("Host build.test\n  User reviewer\n  IdentityFile fixture-key\nHost *\n  User default\n"))
 if err != nil { panic(err) }
 user, err := config.Get("build.test","User")
 if err != nil || user != "reviewer" { panic(fmt.Sprint(user, err)) }
 key, err := config.Get("build.test", "IdentityFile")
 if err != nil || key != "fixture-key" { panic(fmt.Sprint(key, err)) }
 fmt.Println("ssh_config applied first-value precedence to fictional host")
}
