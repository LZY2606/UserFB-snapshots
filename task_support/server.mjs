import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
export async function serve(root) {
  root = path.resolve(root);
  const server = http.createServer((req, res) => {
    try {
      const pathname = decodeURIComponent(new URL(req.url, 'http://localhost').pathname);
      let filename = path.resolve(root, '.' + pathname);
      if (!filename.startsWith(root + path.sep)) throw Error('outside root');
      if (fs.statSync(filename).isDirectory()) filename = path.join(filename, 'index.html');
      let source = fs.readFileSync(filename);
      if (filename.endsWith('.js') || filename.endsWith('.mjs')) {
        source = source.toString().replace(/import\s+\{\s*version\s*\}\s+from\s+['"]\.\.\/package\.json['"];?/, () => 'const version = ' + JSON.stringify(JSON.parse(fs.readFileSync(path.join(root, 'package.json'))).version) + ';');
        source = source.replace(/(from\s*|import\s*)['"](\.[^'"]+)['"]/g, (all, lead, spec) => {
          let target = path.resolve(path.dirname(filename), spec);
          if (fs.existsSync(target) && fs.statSync(target).isDirectory()) target = path.join(target, 'index.js');
          else if (!fs.existsSync(target) && fs.existsSync(target + '.js')) target += '.js';
          return lead + JSON.stringify('/' + path.relative(root, target).split(path.sep).join('/'));
        });
        res.setHeader('Content-Type', 'text/javascript');
      } else res.setHeader('Content-Type', filename.endsWith('.html') ? 'text/html' : 'text/plain');
      res.end(source);
    } catch (error) { res.writeHead(404); res.end(String(error)); }
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  return { server, origin: 'http://127.0.0.1:' + server.address().port };
}
