const {JSDOM} = require('./runtime/node_modules/jsdom');
const assert = require('node:assert/strict');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const html = `<nav><ul id="root">
<li><a id="file" href="#file">File</a><ul id="file-menu">
<li><a id="export" href="#export">Export</a><ul id="export-menu">
<li><a id="pdf" href="#pdf">PDF</a></li><li><a id="svg" href="#svg">SVG</a></li>
</ul></li><li><a id="recent" href="#recent">Recent</a></li></ul></li>
<li><a id="edit" href="#edit">Edit</a></li></ul></nav><div id="portal"></div>`;
const dom = new JSDOM('<!doctype html>'+html,{pretendToBeVisual:true});
const win = dom.window;
for (const name of ['window','document','HTMLElement','Element','Node','CustomEvent','Event','KeyboardEvent','MouseEvent']) {
  Object.defineProperty(globalThis,name,{configurable:true,writable:true,value:name==='window'?win:win[name]});
}
globalThis.requestAnimationFrame = win.requestAnimationFrame.bind(win);
globalThis.cancelAnimationFrame = win.cancelAnimationFrame.bind(win);
const frame = () => new Promise(resolve => win.requestAnimationFrame(resolve));
(async () => {
  const {default:Menubar}=await import(pathToFileURL(path.resolve('src/menubar.js')));
  const menu = new Menubar({menuElement:document.querySelector('#root'),transitionClass:'',transitionDuration:0});
  assert.equal(menu.elements.menuItems.length,2);
  const top=menu.elements.submenuToggles[0];
  const child=top.elements.controlledMenu;
  const nested=child.elements.submenuToggles[0];
  const grandchild=nested.elements.controlledMenu;
  assert.equal(child.elements.parentMenu,menu);
  assert.equal(grandchild.elements.rootMenu,menu);
  assert.equal(document.querySelector('#root').getAttribute('role'),'menubar');
  top.open();nested.open();
  menu.currentEvent='keyboard';grandchild.currentEvent='keyboard';grandchild.focusChild(0);
  await frame();
  assert.equal(document.activeElement.id,'pdf');
  assert.equal(top.dom.toggle.getAttribute('aria-expanded'),'true');
  assert.equal(nested.dom.toggle.getAttribute('aria-expanded'),'true');
  const key = new win.KeyboardEvent('keyup',{key:'Escape',code:'Escape',bubbles:true,cancelable:true});
  document.activeElement.dispatchEvent(key);
  await frame();
  assert.equal(nested.isOpen,false);
  assert.equal(document.activeElement.id,'export');
  assert.equal(top.isOpen,true);
  top.close();
  await frame();
  assert.equal(document.activeElement.id,'file');
  assert.equal(top.dom.toggle.getAttribute('aria-expanded'),'false');
  console.log('MENUBAR_BASELINE_OK levels=3 escape=export close=file aria=collapsed');
  if(process.argv.includes('--witness')) {
    assert.equal(typeof menu.moveSubmenu,'undefined');
    document.querySelector('#portal').appendChild(child.dom.menu);
    assert.equal(menu.dom.menu.contains(child.dom.menu),false);
    assert.equal(child.elements.parentMenu,menu);
    console.log('UPSTREAM_GAP_CONFIRMED moveSubmenu=missing physical_contains=false logical_parent=true');
  }
  dom.window.close();
})().catch(error=>{console.error(error);dom.window.close();process.exitCode=1;});
