import assert from 'node:assert/strict';
import {Trix,createEditor,closeEnvironment,networkAttempts} from './environment.mjs';
const element=await createEditor(),editor=element.editor;
let adds=0,removes=0,edits=0,changes=0,managed;
element.addEventListener('trix-attachment-add',event=>{adds++;managed=event.attachment;});
element.addEventListener('trix-attachment-remove',()=>removes++);
element.addEventListener('trix-attachment-edit',()=>edits++);
element.addEventListener('trix-change',()=>changes++);
try{
 editor.insertString('left right');editor.setSelectedRange([5,5]);
 const attachment=new Trix.Attachment({filename:'A.txt',filesize:1,contentType:'text/plain',url:'/A.txt',href:'/A.txt'});
 editor.insertAttachment(attachment);
 assert.equal(adds,1);assert.equal(managed.id,attachment.id);
 editor.setSelectedRange([5,6]);editor.activateAttribute('caption','Keep this caption');
 const before=editor.getDocument();
 assert.equal(before.toString(),'left \ufffcright\n');
 assert.equal(before.getAttachmentPieceForAttachment(attachment).getCaption(),'Keep this caption');
 editor.recordUndoEntry('plain insertion');editor.setSelectedRange([6,6]);editor.insertString('!');
 assert.equal(editor.getDocument().toString(),'left \ufffc!right\n');
 editor.undo();assert.equal(editor.getDocument().toString(),before.toString());
 editor.redo();assert.equal(editor.getDocument().toString(),'left \ufffc!right\n');
 editor.undo();
 if(process.argv.includes('--starting-point')){
  const snapshot=editor.getSnapshot();
  editor.recordUndoEntry('attribute mutation witness');
  managed.setAttributes({filename:'B.txt',filesize:2,url:'/B.txt',href:'/B.txt'});
  assert.equal(snapshot.document.getAttachments()[0].getFilename(),'B.txt');
  editor.undo();assert.equal(editor.getDocument().getAttachments()[0].getFilename(),'B.txt');
  assert.equal(typeof editor.replaceAttachmentFile,'undefined');
  assert.equal(typeof editor.getAttachmentFileState,'undefined');
  console.log('SOURCE_GAP_OK shared attachment mutates historical snapshot; version replacement API absent');
 }else{
  managed.setAttributes({filename:'B.txt',filesize:2,url:'/B.txt',href:'/B.txt'});
 }
 assert.equal(managed.attachment,attachment);assert.equal(editor.getDocument().getAttachments()[0],attachment);
 assert.equal(editor.getDocument().getAttachmentPieceForAttachment(attachment).getCaption(),'Keep this caption');
 assert.ok(editor.canRedo());
 const redoDepth=editor.undoManager.redoEntries.length;
 managed.setUploadProgress(37);assert.equal(attachment.getUploadProgress(),37);
 managed.setAttributes({url:'/B-ready.txt',href:'/B-ready.txt'});
 assert.equal(editor.undoManager.redoEntries.length,redoDepth);
 assert.equal(adds,1);assert.equal(removes,0);assert.ok(edits>=2);assert.ok(changes>=2);
 assert.equal(element.querySelector('a[href="/B-ready.txt"]')?.getAttribute('href'),'/B-ready.txt');
 assert.match(element.textContent,/Keep this caption/);
 assert.equal(JSON.parse(element.querySelector('[data-trix-attachment]').getAttribute('data-trix-attachment')).filename,'B.txt');
 assert.equal(networkAttempts,0);
 console.log('NETWORK_REQUESTS',networkAttempts);
 console.log('PRODUCTION_BASELINE_OK ordinary undo/redo, attachment DOM, stable wrapper, caption, progress');
}finally{element.remove();await closeEnvironment();}
