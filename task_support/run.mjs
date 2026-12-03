import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';
import { Window } from './node_modules/happy-dom/lib/index.js';
import http from 'node:http';
import https from 'node:https';
import net from 'node:net';
import tls from 'node:tls';
let networkCalls=0;
const blocked=()=>{networkCalls++;throw Error('Network disabled for local DOM checks');};
http.request=https.request=net.connect=net.createConnection=tls.connect=blocked;
const root=path.resolve(import.meta.dirname,'..');
const mode=process.argv[2];
if(!['baseline','target'].includes(mode))throw Error('Use baseline or target');
const target=path.join(root,'tests/section-submit.js');
if(mode==='target'&&(!fs.existsSync(target)||!fs.readFileSync(target,'utf8').trim()))throw Error('Missing or empty tests/section-submit.js');
const window=new Window({url:'http://localhost/'});
const context=vm.createContext(window);
let assertions=0;
const assert={
  ok(value,message='expected truthy'){assertions++;if(!value)throw Error(message);},
  equal(actual,expected,message='equality'){assertions++;if(!Object.is(actual,expected))throw Error(`${message}: ${JSON.stringify(actual)} != ${JSON.stringify(expected)}`);},
  deepEqual(actual,expected,message='deep equality'){assertions++;if(JSON.stringify(actual)!==JSON.stringify(expected))throw Error(`${message}: ${JSON.stringify(actual)} != ${JSON.stringify(expected)}`);}
};
const read=file=>fs.readFileSync(path.join(root,file),'utf8');
try{
  for(const file of ['vendor/jquery.js','vendor/underscore-1.5.2.js','vendor/backbone-1.1.0.js'])vm.runInContext(read(file),context,{filename:file});
  // Upstream scripts/build fileList, concatenated without minification or code changes.
  const files=['form.js','validators.js','fieldset.js','field.js','nestedField.js','editor.js','editors/text.js','editors/textarea.js','editors/password.js','editors/number.js','editors/hidden.js','editors/checkbox.js','editors/select.js','editors/radio.js','editors/checkboxes.js','editors/object.js','editors/nestedmodel.js','editors/date.js','editors/datetime.js'];
  const bundle=read('scripts/build-templates/main.js').replaceAll('{{version}}','0.14.0').replace('{{body}}',files.map(p=>read('src/'+p)).join('\n'));
  vm.runInContext(bundle,context,{filename:'backbone-forms-source.js'});
  const Backbone=window.Backbone;
  const create=options=>{const form=new Backbone.Form(options).render();window.document.body.append(form.el);return form;};
  const {default:baseline}=await import('./baseline.js');
  const observations=await baseline({assert,create,window,Backbone});
  const groups={};
  if(mode==='target'){
    const {default:cases}=await import(pathToFileURL(target).href);
    if(!Array.isArray(cases)||!cases.length)throw Error('No target cases');
    for(const c of cases){
      if(!c.name||typeof c.run!=='function'||!['plan','commit','cancel'].includes(c.group))throw Error('Invalid case');
      const before=assertions;await c.run({assert,create,window,Backbone});
      if(assertions===before)throw Error('Case has no assertions: '+c.name);
      groups[c.group]=(groups[c.group]||0)+1;
    }
    for(const group of ['plan','commit','cancel'])if(!groups[group])throw Error('Missing group '+group);
  }
  console.log(JSON.stringify({ok:true,marker:'FORM_BASELINE_OK',assertions,observations,groups,networkCalls}));
}catch(error){console.error(error.stack);process.exitCode=1;}
finally{await window.happyDOM.abort();window.close();}
