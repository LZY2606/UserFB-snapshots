#!/usr/bin/env node
/**
 * 构建协同适配层的浏览器 IIFE 产物：
 *   src/collab.js -> dist/drawflow-collab.js
 * 浏览器中通过 <script src="../dist/drawflow-collab.js"></script> 引入，
 * 全局命名空间为 window.DrawflowCollab（含 DrawflowCollab / CollabSession /
 * OP_TYPE / COLLAB_CODE / edgeKeyOf / uid 等导出）。
 *
 * 用法：node scripts/build-collab.cjs   （或 npm run build:collab）
 * esbuild 优先使用仓库 .runtime-tools 内的副本，其次解析全局安装。
 */
'use strict';

const path = require('path');

const root = path.join(__dirname, '..');
let esbuild;
const candidates = [
  path.join(root, '.runtime-tools', 'node_modules', 'esbuild'),
  'esbuild',
];
for (const candidate of candidates) {
  try {
    esbuild = require(candidate);
    break;
  } catch (_) {
    // 继续尝试下一个
  }
}
if (!esbuild || typeof esbuild.buildSync !== 'function') {
  console.error('[build:collab] 找不到 esbuild。请先在仓库内安装（例如 npm i -D esbuild），' +
    '或使用 task_support 约定的 .runtime-tools/node_modules。');
  process.exit(1);
}

esbuild.buildSync({
  entryPoints: [path.join(root, 'src', 'collab.js')],
  outfile: path.join(root, 'dist', 'drawflow-collab.js'),
  bundle: true,
  format: 'iife',
  globalName: 'DrawflowCollab',
  target: ['es2018'],
  sourcemap: false,
  logLevel: 'info',
  banner: {
    js: '/*! Drawflow 协同编辑适配层（无服务端 / 传输无关）— 从 src/collab.js 构建，请勿手改产物 */',
  },
});

console.log('[build:collab] 已生成 dist/drawflow-collab.js');
