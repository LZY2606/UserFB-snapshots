import assert from 'node:assert/strict';
import {installDOM} from './dom.mjs';
installDOM();
const {router,mount,unmount,el}=await import('../esm/index.js');
const events=[];
let prepareCalls=0,leaveCalls=0;
class First {
 constructor(){this.el=el('section','first');this.sub=0;events.push('first:new');}
 prepare(){prepareCalls++;}
 leave(){leaveCalls++;}
 onmount(){this.sub++;events.push('first:mount');}
 onunmount(){this.sub--;events.push('first:unmount');}
 update(data){this.el.setAttribute('data-value',String(data));events.push('first:update:'+data);}
}
class Second {
 constructor(){this.el=el('section','second');this.sub=0;events.push('second:new');}
 onmount(){this.sub++;events.push('second:mount');}
 onunmount(){this.sub--;events.push('second:unmount');}
 update(data){this.el.setAttribute('data-value',String(data));events.push('second:update:'+data);}
}
const r=router('main',{first:First,second:Second});
mount(document.body,r);
r.update('first',1);const a=r.view;
assert.equal(a.sub,1);assert.equal(r.el.firstChild,a.el);assert.equal(a.el.getAttribute('data-value'),'1');
r.update('first',2);assert.equal(r.view,a);assert.equal(a.el.getAttribute('data-value'),'2');
r.update('second',3);const b=r.view;
assert.equal(a.sub,0);assert.equal(b.sub,1);assert.equal(a.el.parentNode,null);assert.equal(r.el.firstChild,b.el);
assert.equal(prepareCalls,0);assert.equal(leaveCalls,0);
assert.equal(typeof r.updateAsync,'undefined');assert.equal(typeof r.dispose,'undefined');
assert.deepEqual(events,['first:new','first:mount','first:update:1','first:update:2','second:new','second:mount','first:unmount','second:update:3']);
console.log('SYNC_ROUTER_OK same_route_identity=true first_sub=0 second_sub=1');
console.log('ASYNC_RESOURCE_GAP updateAsync=undefined prepare_calls=0 leave_calls=0');
unmount(document.body,r);
assert.equal(b.sub,0);assert.equal(document.body.childNodes.length,0);
console.log('PARENT_UNMOUNT_OK remaining_subscriptions=0');
