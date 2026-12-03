const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const {createRequire} = require('node:module');
const root = path.resolve(__dirname, '..');
const localRequire = createRequire(path.join(root, 'package.json'));

module.exports = async function loadProduction() {
  const context = vm.createContext({console, setTimeout, clearTimeout});
  const cache = new Map();
  function get(file) {
    if (cache.has(file)) return cache.get(file);
    const mod = new vm.SourceTextModule(fs.readFileSync(file, 'utf8'), {
      context, identifier: file
    });
    cache.set(file, mod);
    return mod;
  }
  async function linker(specifier, parent) {
    if (specifier.startsWith('.')) return get(path.resolve(path.dirname(parent.identifier), specifier));
    if (specifier !== 'cached-iterable') throw new Error('Unexpected dependency: ' + specifier);
    if (!cache.has(specifier)) {
      const exports = localRequire(specifier);
      cache.set(specifier, new vm.SyntheticModule(Object.keys(exports), function() {
        for (const [key, value] of Object.entries(exports)) this.setExport(key, value);
      }, {context, identifier: specifier}));
    }
    return cache.get(specifier);
  }
  const main = get(path.join(root, 'fluent-dom/src/index.js'));
  await main.link(linker);
  await main.evaluate();
  return {
    DOMLocalization: main.namespace.DOMLocalization,
    translateElement: get(path.join(root, 'fluent-dom/src/overlay.js')).namespace.default,
    createDocument: html => localRequire('domino').createDocument(html)
  };
};
