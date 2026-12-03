const assert=require('node:assert/strict');const groups=new Map();let active=null;
function group(name,fn){assert(!groups.has(name),'duplicate group');active=name;groups.set(name,0);try{fn();}finally{active=null;}}
function check(value,message){assert(active,'check outside group');assert.equal(value,true,message);groups.set(active,groups.get(active)+1);}
function finish(names){for(const n of names)assert((groups.get(n)||0)>=3,'missing or empty group: '+n);}
module.exports={group,check,finish};
