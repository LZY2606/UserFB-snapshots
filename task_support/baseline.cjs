'use strict';
const assert = require('node:assert/strict');
const load = require('./load.cjs');
module.exports = function baseline(startingPoint) {
  const realm=load(), { LiteGraph: LG, LGraph } = realm;
  function Source() { this.addOutput('value','number'); }
  Source.prototype.onExecute = function() { this.setOutputData(0,7); };
  function NumberSink() { this.addInput('value','number'); }
  NumberSink.prototype.onExecute = function() { this.seen=this.getInputData(0); };
  function StringSink() { this.addInput('value','string'); }
  StringSink.prototype.onExecute = NumberSink.prototype.onExecute;
  LG.registerNodeType('example/source',Source);
  LG.registerNodeType('example/number_sink',NumberSink);
  LG.registerNodeType('example/string_sink',StringSink);
  function add(g,type) { const n=LG.createNode(type); assert.ok(n);g.add(n);return n; }
  function input(g,name,type) { const n=add(g,'graph/input');n.setProperty('name',name);n.setProperty('type',type);return n; }
  function output(g,name,type) { const n=add(g,'graph/output');n.setProperty('name',name);n.setProperty('type',type);return n; }
  const g=new LGraph(), source=add(g,'example/source'), box=add(g,'graph/subgraph');
  const enter=input(box.subgraph,'in','number'), leave=output(box.subgraph,'out','number');
  assert.ok(enter.connect(0,leave,0));
  assert.ok(source.connect(0,box,box.findInputSlot('in')));
  const sink=add(g,'example/number_sink');assert.ok(box.connect(box.findOutputSlot('out'),sink,0));
  g.runStep(1,false);assert.equal(sink.seen,7);
  const restored=new LGraph();restored.configure(realm.parseJSON(JSON.stringify(g.serialize())));
  restored.runStep(1,false);assert.equal(restored.getNodeById(sink.id).seen,7);
  console.log('NORMAL graph nested_value=7 restored_value=7');
  if (!startingPoint) return;
  const bad=new LGraph(), src=add(bad,'example/source'), outer=add(bad,'graph/subgraph');
  const inlet=input(outer.subgraph,'outer','*'), inner=add(outer.subgraph,'graph/subgraph');
  const deep=input(inner.subgraph,'inner','*'), stringSink=add(inner.subgraph,'example/string_sink');
  assert.ok(deep.connect(0,stringSink,0));assert.ok(inlet.connect(0,inner,inner.findInputSlot('inner')));
  assert.ok(src.connect(0,outer,outer.findInputSlot('outer')));
  bad.runStep(1,false);assert.equal(stringSink.seen,7);
  const directString=add(bad,'example/string_sink');assert.equal(src.connect(0,directString,0),null);
  input(outer.subgraph,'second','number');outer.collapse();
  const a=outer.getConnectionPos(true,0), b=outer.getConnectionPos(true,1);
  assert.deepEqual(Array.from(a),Array.from(b));
  assert.equal(outer.getSlotInPosition(b[0],b[1]).slot,0);
  console.log('SOURCE_GAP wildcard_to_string_value=7 collapsed_inputs=coincident hit_slot=0 direct_type_rejected=yes');
};
