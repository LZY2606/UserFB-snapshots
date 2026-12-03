const fs = require('node:fs');
const path = require('node:path');
const ts = require('./vendor/typescript.cjs');
const root = path.resolve(__dirname, '..');
const modules = {};
for (const pkg of fs.readdirSync(path.join(root, 'packages')).sort()) {
  const dir = path.join(root, 'packages', pkg, 'src');
  for (const name of fs.readdirSync(dir).filter(x => x.endsWith('.ts') && !x.endsWith('.d.ts')).sort()) {
    const input = fs.readFileSync(path.join(dir, name), 'utf8');
    const result = ts.transpileModule(input, {fileName: name, reportDiagnostics: true,
      compilerOptions: {target: ts.ScriptTarget.ES2017, module: ts.ModuleKind.CommonJS}});
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error);
    if (errors.length) throw Error(errors.map(d => ts.flattenDiagnosticMessageText(d.messageText, '\n')).join('\n'));
    modules[pkg + '/' + name.slice(0, -3)] = result.outputText;
  }
}
let bundle = '(function(){const factories={},cache={};\n';
for (const [id, code] of Object.entries(modules)) bundle += `factories[${JSON.stringify(id)}]=function(require,module,exports){\n${code}\n};\n`;
bundle += `function load(id){if(cache[id])return cache[id].exports;if(!factories[id])throw Error('Missing module '+id);const m=cache[id]={exports:{}};factories[id](function(spec){let name;if(spec.startsWith('@phosphor/'))name=spec.slice(10)+'/index';else if(spec.startsWith('./'))name=id.slice(0,id.lastIndexOf('/')+1)+spec.slice(2);else throw Error('External dependency '+spec);return load(name);},m,m.exports);return m.exports;}
window.P=Object.assign({},load('application/index'),load('commands/index'),load('coreutils/index'),load('widgets/index'));})();`;
const out = path.join(root, '.task-build'); fs.mkdirSync(out, {recursive: true});
fs.writeFileSync(path.join(out, 'phosphor.js'), bundle);
console.log('BUILD_OK modules=' + Object.keys(modules).length);
