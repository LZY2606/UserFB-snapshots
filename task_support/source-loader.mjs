import {registerHooks} from 'node:module';
import fs from 'node:fs';
import {fileURLToPath, pathToFileURL} from 'node:url';
registerHooks({
  resolve(specifier, context, next) {
    if (specifier.startsWith('.')) {
      let filename = fileURLToPath(new URL(specifier, context.parentURL));
      if (fs.existsSync(filename) && fs.statSync(filename).isDirectory()) filename += '/index.js';
      else if (!fs.existsSync(filename) && fs.existsSync(filename + '.js')) filename += '.js';
      return next(pathToFileURL(filename).href, context);
    }
    return next(specifier, context);
  },
  load(url, context, next) {
    if (url.endsWith('/package.json')) return {format: 'module', source: 'export const version = ' + JSON.stringify(JSON.parse(fs.readFileSync(fileURLToPath(url))).version), shortCircuit: true};
    if (url.endsWith('.js')) return {format: 'module', source: fs.readFileSync(fileURLToPath(url), 'utf8'), shortCircuit: true};
    return next(url, context);
  }
});
