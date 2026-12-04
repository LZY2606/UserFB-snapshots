import WinBox from '../src/js/winbox.js';
export async function run(check){
 const backstore=document.getElementById('backstore');
 const input=document.createElement('input');input.value='draft 17';backstore.append(input);
 let clicks=0;input.addEventListener('click',()=>clicks++);
 const a=new WinBox({id:'a',title:'Editor',width:380,height:240,x:30,y:40,mount:input});
 const b=new WinBox({id:'b',title:'Tools',width:300,height:180});
 check(WinBox.stack().includes(a)&&WinBox.stack().includes(b),'created windows join live stack');
 check(a.body.firstChild===input&&input.value==='draft 17','mount retains original input and value');
 check(b.focused&&!a.focused,'new visible window takes unique focus');
 a.focus();check(a.focused&&!b.focused,'focus transfers between live windows');
 a.move(45,60).resize(400,250);check(a.x===45&&a.y===60&&a.width===400&&a.height===250,'move and resize update normal geometry');
 a.minimize();check(a.min&&!a.focused&&b.focused,'minimize transfers focus to other live window');
 a.restore();check(!a.min&&a.x===45&&a.y===60&&a.width===400&&a.height===250,'restore keeps normal geometry');
 a.onclose=()=>true;check(a.close()===true&&a.dom.isConnected&&a.body.firstChild===input,'truthy synchronous onclose veto retains window and content');
 a.onclose=()=>false;a.close();check(a.dom===null&&a.body===null&&!WinBox.stack().includes(a),'successful close disposes window and live stack entry');
 check(input.parentNode===backstore&&input.value==='draft 17','successful close returns mount to backstore');
 input.click();check(clicks===1,'returned mount retains original listener');
 b.close();check(WinBox.stack().length===0,'all windows can close normally');
}
