const assert=require('node:assert/strict');
const Moon=require('./build.cjs')(); Moon.config.silent=true; global.Moon=Moon;
const m=Moon.util.m;
const vm=new Moon({data:{title:'A',rows:[{name:'first'},{name:'second'}],selected:1}});
const render=template=>Moon.compile(template).call(vm,m);
let node=render('<input m-model="title">');
assert.equal(node.props.dom.value,'A'); node.meta.eventListeners.input[0]({target:{value:'B'}});
assert.equal(vm.get('title'),'B'); console.log('BASELINE_ROOT_BINDING_OK');
node=render('<input m-model="rows[selected].name">');
assert.equal(node.props.dom.value,'second'); node.meta.eventListeners.input[0]({target:{value:'changed'}});
assert.equal(vm.get('rows')[1].name,'changed'); console.log('BASELINE_DYNAMIC_MEMBER_OK');
node=render('<div><input m-for="row, i in rows" m-model="row.name"></div>');
assert.equal(node.children[0].props.dom.value,'first');
let err; try {node.children[0].meta.eventListeners.input[0]({target:{value:'edit'}});} catch(e){err=e;}
assert.ok(err instanceof TypeError); assert.equal(vm.get('rows')[0].name,'first');
console.log('BASELINE_ALIAS_WRITEBACK_GAP_CONFIRMED');
// Upstream compiler returns a function for this non-writable expression; no structured diagnostic.
assert.equal(typeof Moon.compile('<input m-model="title + 1">'),'function');
console.log('BASELINE_DIAGNOSTIC_GAP_CONFIRMED');
