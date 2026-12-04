const assert=require('node:assert/strict');
exports.makeCheck=function(required) {
  const groups=new Map();let current;
  return {
    async group(name,fn){assert(!groups.has(name),'duplicate group');current=name;groups.set(name,0);await fn();current=null;},
    ok(value,message='assertion'){assert(current,'outside group');groups.set(current,groups.get(current)+1);assert(value,message);},
    equal(a,b,message){this.ok(require('node:util').isDeepStrictEqual(a,b),message||`${JSON.stringify(a)} != ${JSON.stringify(b)}`);},
    finish(){for(const g of required)assert(groups.get(g)>0,'no assertions: '+g);return Object.fromEntries(groups);}
  };
};
