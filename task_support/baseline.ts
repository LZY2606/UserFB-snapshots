import assert from 'node:assert/strict';
import MailComposer from '../src/mail-composer/index.ts';
const m=new MailComposer({from:'a@example.test',to:'b@example.test',bcc:'hidden@example.test',subject:'x',text:'hello',messageId:'<fixed@example.test>',date:new Date('2020-01-01T00:00:00Z')}).compile();
const built=await new Promise<Buffer>((resolve,reject)=>m.build((e,b)=>e?reject(e):resolve(b)));
assert.match(built.toString(), /Message-ID: <fixed@example.test>/i);assert.doesNotMatch(built.toString(), /Bcc:/i);assert.deepEqual(m.getEnvelope().to,['b@example.test','hidden@example.test']);console.log('MAIL_SOURCE_BASELINE_OK');
