// 回放脚本：
//   node scripts/replay.ts            样例文档按 1–4 字节随机切 200 次，与整块解析对比
//   node scripts/replay.ts --mem 16   默认选项解析约 16 MiB 中文正文，打印峰值 RSS
import { readFileSync } from "node:fs";
import { JSONParser, Tokenizer } from "../src/index.ts";

function lcg(seed: number): () => number {
  let s = seed >>> 0;
  return () => {
    s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
    return s;
  };
}

type Rec = string;

function runTokenizer(bytes: Uint8Array, sizes: () => number): Rec[] {
  const out: Rec[] = [];
  const t = new Tokenizer();
  t.onToken = ({ token, value, offset }) => {
    out.push(`${token}|${JSON.stringify(value)}|${offset}`);
  };
  t.onError = (err) => {
    out.push(`ERROR|${err.message}`);
  };
  for (let i = 0; i < bytes.length; ) {
    const n = sizes();
    t.write(bytes.subarray(i, i + n));
    i += n;
  }
  if (!t.isEnded) t.end();
  return out;
}

function runParser(bytes: Uint8Array, sizes: () => number): string {
  let root: unknown;
  let error: string | undefined;
  const p = new JSONParser();
  p.onValue = ({ value, stack }) => {
    if (stack.length === 0) root = value;
  };
  p.onError = (err) => {
    error ??= err.message;
  };
  for (let i = 0; i < bytes.length; ) {
    const n = sizes();
    p.write(bytes.subarray(i, i + n));
    i += n;
  }
  if (!p.isEnded) p.end();
  return error ? `ERROR ${error}` : JSON.stringify(root);
}

function splitCheck(file: string, rounds: number): void {
  const bytes = new Uint8Array(readFileSync(file));
  const whole = () => bytes.length;
  const refTokens = runTokenizer(bytes, whole);
  const refValue = JSON.stringify(JSON.parse(new TextDecoder().decode(bytes)));
  const wholeValue = runParser(bytes, whole);
  console.log(
    `${file}: ${bytes.length} bytes, ${refTokens.length} tokens, whole-buffer parse ${
      wholeValue === refValue ? "matches" : "DIFFERS from"
    } JSON.parse`,
  );
  let bad = 0;
  let firstBad: number | undefined;
  for (let seed = 1; seed <= rounds; seed++) {
    const r = lcg(seed);
    const tokens = runTokenizer(bytes, () => 1 + (r() % 4));
    const r2 = lcg(seed);
    const value = runParser(bytes, () => 1 + (r2() % 4));
    const same =
      value === refValue &&
      tokens.length === refTokens.length &&
      tokens.every((x, k) => x === refTokens[k]);
    if (!same) {
      bad += 1;
      firstBad ??= seed;
    }
  }
  console.log(
    `random 1-4 byte chunks: ${rounds - bad}/${rounds} identical, ${bad} differ` +
      (firstBad !== undefined ? ` (first differing seed: ${firstBad})` : ""),
  );
}

const SENTENCES = [
  "订单服务在高峰期出现了短暂的超时，",
  "我们已经把缓存命中率从百分之六十提升到了九十，",
  "请在明天上午十点前确认发布窗口。",
  "用户反馈搜索结果排序不稳定😕，",
  "回滚脚本已经验证通过✅；",
  "日志里能看到重复的告警（同一个工单号），",
  "下一步需要和数据组对齐口径——",
  "整体延迟下降明显🚀。",
];

function memCheck(mib: number): void {
  const enc = new TextEncoder();
  const pieces = SENTENCES.map((s) => enc.encode(s));
  const head = enc.encode('{"id":"long-reply","content":"');
  const tail = enc.encode('","done":true}');
  const target = mib * 1024 * 1024;

  const before = process.resourceUsage().maxRSS * 1024;
  const baseRss = process.memoryUsage().rss;
  let length = -1;
  const p = new JSONParser();
  p.onValue = ({ value, key }) => {
    if (key === "content") length = (value as string).length;
  };
  p.write(head);
  const r = lcg(7);
  let sent = 0;
  let chars = 0;
  while (sent < target) {
    const size = 1024 + (r() % 63) * 1024;
    const chunk = new Uint8Array(size + 256);
    let used = 0;
    while (used < size) {
      const k = r() % pieces.length;
      chunk.set(pieces[k], used);
      used += pieces[k].length;
      chars += SENTENCES[k].length;
    }
    p.write(chunk.subarray(0, used));
    sent += used;
  }
  p.write(tail);
  const peak = process.resourceUsage().maxRSS * 1024;
  const mb = (n: number) => (n / 1048576).toFixed(1);
  console.log(
    `content: ${mb(sent)} MiB utf-8, ${length} chars (expected ${chars})`,
  );
  console.log(
    `rss before parse: ${mb(Math.max(before, baseRss))} MiB, peak rss: ${mb(peak)} MiB, growth: ${mb(peak - Math.max(before, baseRss))} MiB`,
  );
}

const memIdx = process.argv.indexOf("--mem");
if (memIdx !== -1) {
  memCheck(Number(process.argv[memIdx + 1] ?? 16));
} else {
  const file =
    process.argv[2] ?? new URL("../fixtures/chat-zh.json", import.meta.url).pathname;
  splitCheck(file, 200);
}
