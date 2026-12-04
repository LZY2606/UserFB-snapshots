#!/usr/bin/env node
// Generates package/manifest.json from the payload tree metadata.
// Run: node scripts/build-package-manifest.mjs
// The wizard itself only reads the resulting manifest and verifies hashes.
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const pkgDir = path.join(root, 'package');

const sha256 = (p) => crypto.createHash('sha256').update(fs.readFileSync(p)).digest('hex');

const files = [
  { id: 'app-launcher', path: 'payload/bin/intranet-desk', target: 'bin/intranet-desk', mode: '0755', kind: 'file' },
  { id: 'app-cmd', path: 'payload/bin/intranet-desk.cmd', target: 'bin/intranet-desk.cmd', mode: '0644', kind: 'file' },
  {
    id: 'app-config', path: 'payload/conf/intranet.conf.tmpl', target: 'conf/intranet.conf',
    mode: '0644', kind: 'config', template: true,
    values: { APP_NAME: '内网桌面工作台', SERVER: 'intranet.example.internal', PORT: '8080', ENV: 'demo' },
  },
  { id: 'welcome', path: 'payload/assets/welcome.txt', target: 'assets/welcome.txt', mode: '0644', kind: 'file' },
  { id: 'brand', path: 'payload/assets/brand.txt', target: 'assets/brand.txt', mode: '0644', kind: 'file' },
  { id: 'servers', path: 'payload/data/servers.json', target: 'data/servers.json', mode: '0644', kind: 'file' },
  { id: 'guide', path: 'payload/docs/guide.txt', target: 'docs/guide.txt', mode: '0644', kind: 'file' },
  { id: 'version', path: 'payload/version.txt', target: 'version.txt', mode: '0644', kind: 'file' },
];

for (const f of files) {
  const abs = path.join(pkgDir, f.path);
  if (!fs.existsSync(abs)) throw new Error('missing payload: ' + f.path);
  f.sha256 = sha256(abs);
}

const manifest = {
  schema: 'wizard-package/v1',
  name: 'intranet-desk',
  displayName: '内网桌面工作台（离线演示）',
  version: '1.4.0',
  description: '离线演示安装包：全部文件位于 package/ 目录，清单含 SHA-256，安装过程不下载任何内容。',
  dirs: ['bin', 'conf', 'assets', 'data', 'docs', 'logs'],
  files,
};

fs.writeFileSync(path.join(pkgDir, 'manifest.json'), JSON.stringify(manifest, null, 2) + '\n');
// Ensure the shell launcher carries the executable bit in the working tree.
fs.chmodSync(path.join(pkgDir, 'payload/bin/intranet-desk'), 0o755);
console.log('package/manifest.json written with', files.length, 'entries');
