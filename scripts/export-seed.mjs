// 把 web/engine.mjs 中浏览器与 checks 共用的材料示例布局导出为 JSON 测试夹具，
// 供 Go 校验服务的测试读取（server/seed_fixture_test.go），保证两端校验的是同一份布局。
// 用法：node scripts/export-seed.mjs
import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { createSeedLayout } from '../web/engine.mjs';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const outDir = join(root, 'server', 'testdata');
mkdirSync(outDir, { recursive: true });
const out = join(outDir, 'seed-layout.json');
writeFileSync(out, JSON.stringify(createSeedLayout(), null, 2) + '\n', 'utf8');
console.log('wrote', out);
