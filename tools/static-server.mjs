#!/usr/bin/env node
/*
 * 桌面浏览器演示服务器（仅 Node 标准库，无第三方依赖）。
 * 把 APK 内完全相同的 assets/web 目录通过 HTTP 提供出来，
 * 页面自动切换到 localStorage + <input type=file> 的浏览器适配器，
 * 用于在没有模拟器/真机时演示握手、待领取区与回执去重。
 *
 * 用法：node tools/static-server.mjs [port]   （默认 8765）
 */
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';

export const root = path.resolve(
  path.dirname(fileURLToPath(import.meta.url)),
  '..', 'app', 'src', 'main', 'assets', 'web');

const mime = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.txt': 'text/plain; charset=utf-8',
};

/* 导出便于无端口测试：静态资源路由、MIME、目录跳转与越界拦截 */
export function isInside(baseDir, target) {
  return target === baseDir || target.startsWith(baseDir + path.sep);
}

export function resolveAssetPath(baseDir, reqUrl) {
  const urlPath = decodeURIComponent(new URL(reqUrl, 'http://x').pathname);
  const safe = path.normalize(path.join(baseDir, urlPath));
  if (!isInside(baseDir, safe)) {
    return {status: 403};
  }
  const file = fs.existsSync(safe) && fs.statSync(safe).isDirectory()
    ? path.join(safe, 'index.html') : safe;
  if (!fs.existsSync(file)) {
    return {status: 404};
  }
  return {status: 200, file};
}

export function createHandler(baseDir) {
  return function handler(req, res) {
    const resolved = resolveAssetPath(baseDir, req.url);
    if (resolved.status !== 200) {
      res.writeHead(resolved.status);
      res.end(resolved.status === 403 ? 'forbidden' : 'not found');
      return;
    }
    res.writeHead(200, {
      'Content-Type': mime[path.extname(resolved.file)] || 'application/octet-stream',
      'Cache-Control': 'no-store',
    });
    fs.createReadStream(resolved.file).pipe(res);
  };
}

const isMain = process.argv[1] &&
  import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href;
if (isMain) {
  const port = Number(process.argv[2] || 8765);
  http.createServer(createHandler(root)).listen(port, () => {
    console.log(`演示页面: http://localhost:${port}/  （目录 ${root}）`);
  });
}
