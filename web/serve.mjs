// Static preview fallback for environments where the Go server cannot bind a
// local port (for example some sandboxes return EPERM for listen). It serves
// the same web/ files read-only, without the persistence API; built-in samples
// still work. Prefer `go run ./cmd/editor` for the full app.
//
// Usage: node web/serve.mjs [port]
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const port = Number(process.argv[2] || 8765);
const types = {
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.html': 'text/html; charset=utf-8',
};

http.createServer((req, res) => {
  const rel = decodeURIComponent((req.url || '/').split('?')[0]);
  if (rel.startsWith('/api/')) {
    res.writeHead(503, { 'Content-Type': 'application/json; charset=utf-8' });
    res.end(JSON.stringify({ error: 'persistence API requires the Go server: go run ./cmd/editor' }));
    return;
  }
  const file = rel === '/' ? 'index.html' : rel.replace(/^\//, '');
  if (file.includes('..')) {
    res.writeHead(400, { 'Content-Type': 'text/plain' });
    res.end('bad path');
    return;
  }
  const full = path.join(here, file);
  fs.readFile(full, (err, buf) => {
    if (err) {
      res.writeHead(404, { 'Content-Type': 'text/plain' });
      res.end('not found');
      return;
    }
    res.writeHead(200, {
      'Content-Type': types[path.extname(full)] || 'application/octet-stream',
      'Cache-Control': 'no-store',
    });
    res.end(buf);
  });
}).listen(port, '127.0.0.1', () => {
  console.log(`static preview (read-only, no persistence): http://127.0.0.1:${port}`);
});
