package main
import (
 "fmt"
 "os"
 "github.com/rivo/tview"
 "github.com/gdamore/tcell/v2"
)
func must(ok bool, msg string) { if !ok { fmt.Fprintln(os.Stderr,msg); os.Exit(1) } }
func main() {
 s:=tcell.NewSimulationScreen(""); must(s.Init()==nil,"screen Init"); defer s.Fini(); s.SetSize(30,10)
 t:=tview.NewTable().SetFixed(1,1).SetSelectable(true,true)
 for r:=0;r<6;r++ { for c:=0;c<4;c++ {t.SetCell(r,c,tview.NewTableCell(fmt.Sprintf("%d:%d",r,c)))}}
 t.SetRect(0,0,18,8); t.Select(2,2); t.SetOffset(1,1); t.Draw(s)
 for _,rc:=range [][2]int{{0,0},{2,2},{3,3}} {r,c:=rc[0],rc[1];x,y,w:=t.GetCell(r,c).GetLastPosition(); rr,cc:=t.CellAt(x,y);must(w>0&&rr==r&&cc==c,fmt.Sprintf("position %v -> %d,%d at %d,%d width %d",rc,rr,cc,x,y,w));ch,_,_,_:=s.GetContent(x,y);must(ch==rune('0'+r),"drawn cell text")}
 calls:=0;t.SetSelectionChangedFunc(func(r,c int){calls++;must(r==3&&c==2,"callback coords")}); t.InputHandler()(tcell.NewEventKey(tcell.KeyDown,0,tcell.ModNone),func(tview.Primitive){});r,c:=t.GetSelection();must(r==3&&c==2&&calls==1,"keyboard selection");t.Draw(s)
 a:=tview.NewTable().SetCell(0,0,tview.NewTableCell("abcdefghijkl").SetMaxWidth(4)).SetCellSimple(1,0,"B");a.SetRect(0,0,10,4);a.Draw(s);x,y,w:=a.GetCell(0,0).GetLastPosition();_,ny,_:=a.GetCell(1,0).GetLastPosition();ch,_,_,_:=s.GetContent(x+w-1,y);must(w==4&&ny==y+1&&ch=='…',fmt.Sprintf("single line baseline width=%d nextY=%d ellipsis=%q",w,ny,ch))
 fmt.Println("UPSTREAM_TABLE_OK fixed-hit=3 keyboard=3,2 callback=1 maxwidth=4 rowstep=1 ellipsis=true")
}
