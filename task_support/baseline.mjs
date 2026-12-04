import {createConsole} from './host.mjs';
export async function baseline(c){
 const h=await createConsole();const {logger}=h;
 try{
  logger.log('head\na\nb');logger.log('middle');logger.log('tail\nz');
  c.check(logger._logs.length===3,'three production Log instances');
  c.check(logger._logs[0].text()==='head\na\nb','full multiline production text');
  logger.log('tail\nz');
  c.check(logger._logs.length===3&&logger._logs[2].count===2,'existing duplicate merge');
  logger.groupCollapsed('group');logger.log('hidden');logger.groupEnd();
  const header=logger._logs[3],child=logger._logs[4];
  c.check(child.collapsed===true&&!logger._displayLogs.includes(child),'existing group hides child');
  logger.toggleGroup(header);
  c.check(!child.collapsed&&logger._displayLogs.includes(child),'existing group opens');
  const rows=logger._displayLogs;
  for(const row of rows){row.height=40;row.width=320;}
  logger._renderViewport({topTolerance:0,bottomTolerance:0});
  c.check(logger._el.children.length>0&&logger._el.children.length<rows.length,'production viewport mounts subset');
  const before=logger._el.firstElementChild;
  h.element.scrollTop=120;logger._renderViewport({topTolerance:0,bottomTolerance:0});
  c.check(logger._el.firstElementChild!==before,'production viewport changes mounted rows');
  const state={current:{value:7}};logger.log(state);const objectLog=logger._logs.at(-1);
  c.check(objectLog.args[0]===state,'production Log retains live object identity');
  state.current={value:9};c.check(objectLog.args[0].current.value===9,'existing lazy object follows reference');
  const descriptor=Object.getOwnPropertyDescriptor(state,'current');c.check(descriptor.writable&&descriptor.configurable&&'value' in descriptor,'business property remains ordinary data');
  logger.setGlobal('inspectValue',()=>state.current.value);
  logger._injectGlobal();c.check(window.inspectValue()===9,'production helper injection');logger._clearGlobal();
  c.check(logger._evalJs('1+8')===9,'production expression evaluation');
  c.check(typeof logger.watchPath==='undefined','watch feature absent witness');
  console.log('BASELINE_WATCH text=3 duplicate=2 group=hide/open viewport=changed object=live helper=9 watch=absent');
 }finally{h.close();}
}
