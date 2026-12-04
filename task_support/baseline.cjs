const {createHost}=require('./host.cjs');
const path=require('node:path');
exports.run=async function(check) {
  const h=createHost();
  const first=[...h.windows.values()][0];
  await check.group('window-close',async()=>{
    const second=h.open();
    check.equal(h.windows.size,2,'real AbrApplication.open registers two windows');
    first.close();
    check.ok(!first.destroyed,'real AbrWindow close handler prevents immediate close');
    check.ok(h.trace.some(x=>x[0]==='send'&&x[1]===first.id&&x[3]==='closeWindow'),'close is sent to renderer');
    second.destroy();
    check.equal(h.abrApp.windows[second.id],null,'real closed callback clears registry');
  });
  await check.group('document-decisions',async()=>{
    const w=h.open(),r=h.documentFor(w);h.choose(1);r.doc.close(false,true);
    check.ok(w.destroyed,'real discard path destroys window');
    check.equal(r.state().watchClosed,1,'discard releases watcher');
    const w2=h.open(),r2=h.documentFor(w2);h.choose(2);r2.doc.close(false,true);
    check.ok(!w2.destroyed,'save remains asynchronous');
    check.equal(h.writes.length,1,'production save queues one file write');
    check.equal(h.writes[0].data,'first','production getData reaches write boundary');
    h.writes[0].callback(null);
    check.ok(w2.destroyed,'successful save callback closes window');
  });
  await check.group('starting-gap',async()=>{
    const w=h.open(),r=h.documentFor(w);h.choose(0);r.doc.close(false,true);
    check.ok(!w.destroyed,'cancel preserves window');
    check.equal(r.state().data,'first','cancel preserves document');
    check.equal(r.state().watchClosed,1,'upstream closes watcher even after cancel');
    const commands=h.main.load(path.resolve(__dirname,'../app/commands-main.js'));
    commands.quit(h.abrApp);
    check.equal(h.quitCalls,1,'upstream quit delegates straight to app');
    check.ok(!h.app.listenerCount('before-quit'),'no prepare coordinator is installed by application');
  });
};
