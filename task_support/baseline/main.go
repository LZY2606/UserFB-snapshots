package main
import("fmt";"github.com/nicksnyder/go-i18n/v2/i18n";"golang.org/x/text/language")
func main(){b:=i18n.NewBundle(language.English);b.MustAddMessages(language.English,&i18n.Message{ID:"files",One:"{{.PluralCount}} file",Other:"{{.PluralCount}} files"});l:=i18n.NewLocalizer(b,"en");for n,want:=range map[int]string{1:"1 file",2:"2 files"}{s,e:=l.Localize(&i18n.LocalizeConfig{MessageID:"files",PluralCount:n});if e!=nil||s!=want{panic(fmt.Sprint(s,e))}};fmt.Println("GOI18N_SOURCE_BASELINE_OK")}
