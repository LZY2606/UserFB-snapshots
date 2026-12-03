const assert = require('node:assert/strict');
const Estraverse = require('../estraverse');
const id = name => ({type: 'Identifier', name});
const tree = {type:'Program',body:[{type:'ExpressionStatement',
 expression:{type:'CallExpression',callee:id('record'),arguments:[id('specimen')]}}]};
const names = [];
Estraverse.traverse(tree,{enter(node) {
  if(node.type === 'Identifier') names.push([node.name, this.path()]);
}});
assert.deepEqual(names, [
  ['record',['body',0,'expression','callee']],
  ['specimen',['body',0,'expression','arguments',0]]
]);
console.log('estraverse visited two inert identifiers with paths');
