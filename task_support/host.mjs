import fs from 'node:fs';
import vm from 'node:vm';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {JSDOM} from './vendor/node_modules/jsdom/lib/api.js';
const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
export function createHost() {
  const dom = new JSDOM('<!doctype html><html><body></body></html>', {url: 'http://localhost/', runScripts: 'outside-only'});
  const {window} = dom;
  const context = dom.getInternalVMContext();
  Object.assign(context, {mxLoadResources: false, mxLoadStylesheets: false, mxBasePath: 'javascript/src'});
  const client = fs.readFileSync(path.join(root, 'javascript/src/js/mxClient.js'), 'utf8');
  vm.runInContext(client, context, {filename: 'mxClient.js'});
  const includes = [...client.matchAll(/mxClient\.include\(mxClient.basePath\+'\/js\/([^']+)'\)/g)];
  if (includes.length < 100) throw new Error('Incomplete mxGraph production source list');
  for (const [,name] of includes) {
    vm.runInContext(fs.readFileSync(path.join(root, 'javascript/src/js', name), 'utf8'), context, {filename: name});
  }
  return {window, document: window.document, mx: context, close: () => window.close()};
}
