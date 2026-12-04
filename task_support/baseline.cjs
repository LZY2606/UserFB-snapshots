'use strict';
const assert = require('node:assert/strict');
const {load} = require('./load.cjs');
const {dockspawn:d, document} = load();
const root=document.createElement('div');root.style.width='610px';root.style.height='400px';document.body.appendChild(root);
const manager=new d.DockManager(root);manager.initialize();
function panel(id) {
 const element=document.createElement('div');element.id=id;document.body.appendChild(element);
 const container=new d.PanelContainer(element,manager,id);container.resize(300,300);return container;
}
const editor=panel('editor');manager.dockFill(manager.context.model.rootNode,editor);
const tools=panel('tools');manager.dockRight(manager.context.model.rootNode,tools);
const model=manager.context.model, tree=model.rootNode;
assert.equal(tree.container.containerType,'horizontal');
assert.equal(tree.children.length,2);assert.equal(tree.children[0].parent,tree);assert.equal(tree.children[1].parent,tree);
const widths=()=>Array.from(tree.children,n=>n.container.width);
assert.deepEqual(widths(),[405,200]);
manager.resize(1010,400);assert.deepEqual(widths(),[672,333]);
manager.resize(610,400);assert.deepEqual(widths(),[404,201]);
const bar=tree.container.splitterPanel.spiltterBars[0];
bar._performDrag(20,0);assert.deepEqual(widths(),[424,181]);
bar._performDrag(500,0);assert.deepEqual(widths(),[424,181]);
assert.equal(bar.minPanelSize,50);
const floating=panel('floating');
const snapshot=()=>JSON.stringify({widths:widths(),kids:tree.children.map(n=>n.container.containerType),parent:tree.parent===undefined,rootWidth:root.clientWidth});
const before=snapshot(), first=tree.children[0], second=tree.children[1];
const bounds=manager.layoutEngine.getDockBounds(tree,floating,'horizontal',false);
assert.equal(snapshot(),before);assert.equal(tree.children[0],first);assert.equal(tree.children[1],second);
assert.ok(Number.isFinite(bounds.width)&&bounds.width>0);assert.equal(bounds.height,400);
assert.equal(floating.elementContent.id,'floating');
assert.equal(typeof manager.setConstraints,'undefined');assert.equal(typeof manager.setSplitWeights,'undefined');
let saveError='',loadError='';
try {manager.saveState()}catch(e){saveError=String(e)}
try {manager.loadState('{}')}catch(e){loadError=String(e)}
assert.match(saveError,/forEach/);assert.match(loadError,/_json/);assert.equal(snapshot(),before);
console.log('BASELINE_OK real_manager panels split_drag pure_dock_preview widths=405,200->672,333->404,201');
console.log('GAP_WITNESS constraints_api=undefined fixed_drag_min=50 save_childNodes_failure load_undefined_json');
