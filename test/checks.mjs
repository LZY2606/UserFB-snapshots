// 真实实现检查：normal / counterexample / recovery 三组，每组至少一条断言。
// 运行：node task_support/run-checks.mjs
import { DraftModel } from '../src/draft-model.mjs';
import {
  buildEml, parseEml, chooseBoundary, extractReferencedCids,
  base64Wrapped, fromBase64, CRLF,
} from '../src/mime.mjs';
import { sanitizeHtml } from '../src/sanitize.mjs';

const enc = new TextEncoder();
const dec = new TextDecoder('utf-8');

function headerNames(rawText) {
  const headEnd = rawText.indexOf(CRLF + CRLF);
  const headBlock = rawText.slice(0, headEnd);
  return headBlock.split(CRLF).filter(Boolean).map((line) => line.split(':')[0].toLowerCase());
}

// 收集 eml 中实际使用的三条 boundary。
function boundariesOf(rawText) {
  const out = [];
  const re = /boundary="([^"]+)"/g;
  let m;
  while ((m = re.exec(rawText)) !== null) out.push(m[1]);
  return out;
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const model = new DraftModel();
      model.setHeaders({ to: 'support@example.com', subject: 'Product diagrams' });

      // 材料 normal 用例：两个同名 a.png，字节不同。
      const r1 = model.addResource({ name: 'a.png', bytes: new Uint8Array([1]), mediaType: 'image/png' });
      const r2 = model.addResource({ name: 'a.png', bytes: new Uint8Array([2]), mediaType: 'image/png' });
      c.ok(r1.cid !== r2.cid, '两个同名资源必须分配不同 Content-ID');
      c.ok(r1.cid !== 'a.png' && r2.cid !== 'a.png', '身份不能是文件名');

      model.setText('See diagram one and diagram two.');
      model.setHtml('<p>Diagrams:</p>');
      model.insertImageReference(r1.cid, { alt: 'one' });
      model.insertImageReference(r2.cid, { alt: 'two' });

      // 正文引用分别指向各自 cid。
      const refs = extractReferencedCids(model.state.htmlBody);
      c.equal(refs.has(r1.cid), true, '正文引用第一个 cid');
      c.equal(refs.has(r2.cid), true, '正文引用第二个 cid');

      const eml = model.exportEml();
      const raw = dec.decode(eml);

      // CRLF 规则：整个文件不允许裸 LF。
      c.ok(/\r\n/.test(raw), '使用 CRLF 行结束');
      c.equal(raw.includes('\n') && /[^\r]\n/.test(raw), false, '不得出现裸 LF');

      // 顶层头字段白名单。
      const allowedTop = new Set(['to', 'subject', 'mime-version', 'content-type']);
      for (const name of headerNames(raw)) {
        c.equal(allowedTop.has(name), true, `顶层头字段受白名单限制: ${name}`);
      }
      c.equal(raw.startsWith('To: support@example.com' + CRLF), true, 'To 仅作文本草稿写入头');
      c.ok(!/^Date:/m.test(raw) && !/^Message-ID:/m.test(raw), '不生成 Date 或 Message-ID');

      // 三层结构：mixed > alternative > related。
      c.ok(/Content-Type: multipart\/mixed; boundary="[^"]+"/.test(raw), '顶层 multipart/mixed');
      c.ok(/Content-Type: multipart\/alternative; boundary="[^"]+"/.test(raw), '内含 multipart/alternative');
      c.ok(/Content-Type: multipart\/related; boundary="[^"]+"; type="text\/html"/.test(raw),
        'HTML 与内联图片放在 multipart/related');
      c.ok(/Content-Type: text\/plain; charset=UTF-8/.test(raw), '保留 text/plain 版');
      c.ok(/Content-Type: text\/html; charset=UTF-8/.test(raw), '保留 text/html 版');

      // 内联部件用独立 Content-ID 关联，二进制走 Base64。
      c.ok(raw.includes(`Content-ID: <${r1.cid}>`), '第一张图有自己的 Content-ID 头');
      c.ok(raw.includes(`Content-ID: <${r2.cid}>`), '第二张图有自己的 Content-ID 头');
      const cteCount = (raw.match(/Content-Transfer-Encoding: base64/g) || []).length;
      c.ok(cteCount >= 4, '正文与二进制资源均使用 Base64 传输编码');
      c.equal(base64Wrapped(new Uint8Array([1, 2, 255])).length > 0, true, 'Base64 折行函数可用');

      // 边界串不得出现在任一部件（解码后）内容中。
      const parsed = parseEml(eml);
      const decodedContents = [
        enc.encode(parsed.textBody), enc.encode(parsed.htmlBody),
        ...parsed.resources.map((r) => r.bytes),
      ];
      for (const b of boundariesOf(raw)) {
        const needle = enc.encode(b);
        for (const content of decodedContents) {
          let hit = false;
          outer: for (let i = 0; i <= content.length - needle.length; i++) {
            for (let j = 0; j < needle.length; j++) if (content[i + j] !== needle[j]) continue outer;
            hit = true; break;
          }
          c.equal(hit, false, `边界串 ${b} 不得出现在部件内容中`);
        }
      }

      // 重新导入：两个同名资源仍分得开，字节各自保留，两个正文版本都在。
      c.equal(parsed.resources.length, 2, '导入后资源数量不变');
      const names = parsed.resources.map((r) => r.name);
      c.equal(names, ['a.png', 'a.png'], '两个同名资源名都保留');
      const cids = parsed.resources.map((r) => r.cid);
      c.equal(new Set(cids).size, 2, '两个同名资源 cid 仍互不相同');
      const byCid = Object.fromEntries(parsed.resources.map((r) => [r.cid, r]));
      c.equal(Array.from(byCid[r1.cid].bytes), [1], '第一个 cid 仍指向字节 01');
      c.equal(Array.from(byCid[r2.cid].bytes), [2], '第二个 cid 仍指向字节 02');
      c.equal(parsed.textBody, 'See diagram one and diagram two.', '纯文本版保留');
      c.ok(parsed.htmlBody.includes(`cid:${r1.cid}`) && parsed.htmlBody.includes(`cid:${r2.cid}`),
        'HTML 版及其 cid 引用保留');
      c.equal(parsed.to, 'support@example.com', '收件人文本回填');

      // 二进制附件往返：加入一个非图片附件。
      const bin = model.addResource({
        name: 'spec.pdf', bytes: new Uint8Array([0, 1, 2, 254, 255]), mediaType: 'application/pdf',
        role: 'attachment',
      });
      const re2 = DraftModel.importEml(model.exportEml());
      const got = re2.getResource(bin.cid);
      c.equal(Array.from(got.bytes), [0, 1, 2, 254, 255], '二进制附件 Base64 往返无损');
      c.equal(got.role, 'attachment', '附件角色保留');

      // 删除被引用图片：先拦截并列引用位置，确认后 img 元素一起消失。
      const blocked = model.removeResource(r1.cid);
      c.equal(blocked.blocked, true, '未确认时删除被引用图片必须被拦截');
      c.ok(blocked.references.length >= 1, '拦截结果列出引用位置');
      c.equal(blocked.references[0].cid, r1.cid, '引用位置指向正确 cid');
      const confirmed = model.removeResource(r1.cid, { confirm: true });
      c.equal(confirmed.removed, true, '确认后允许删除');
      c.equal(model.state.htmlBody.includes(r1.cid), false, '确认后对应图片元素被移除');
      c.equal(model.getResource(r1.cid), null, '资源本身已移除');
      c.ok(model.state.htmlBody.includes(r2.cid), '另一张图片的引用不受影响');

      // 受限 HTML：脚本与外链被清除，cid 图片保留。
      const dirty = '<p onclick="x=1">hi</p><script>alert(1)</script>' +
        '<img src="http://evil.test/x.png"><img src="cid:ok123">';
      const clean = sanitizeHtml(dirty);
      c.equal(clean.includes('<script'), false, '脚本标签必须被清除');
      c.equal(clean.includes('onclick'), false, '事件属性必须被清除');
      c.equal(clean.includes('http://evil.test'), false, '外链图片必须被清除');
      c.ok(clean.includes('src="cid:ok123"'), 'cid 内联图片保留');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      // 材料 counterexample 用例：重命名 a.png -> b.png，正文 cid:img1 不变。
      const model = new DraftModel();
      const r = model.addResource({ name: 'a.png', bytes: new Uint8Array([7]), mediaType: 'image/png' });
      const fixedCid = r.cid;
      model.setHtml('<p><img src="cid:' + fixedCid + '" alt="diagram"></p>');
      const htmlBefore = model.state.htmlBody;

      model.renameResource(fixedCid, 'b.png');
      c.equal(r.cid, fixedCid, '重命名不改变 Content-ID 身份');
      c.equal(r.name, 'b.png', '显示文件名已更新');
      c.equal(model.state.htmlBody, htmlBefore, '正文 HTML 不随重命名变化');
      c.ok(model.state.htmlBody.includes('cid:' + fixedCid), '正文 cid 引用保持不变');

      const eml = model.exportEml();
      const raw = dec.decode(eml);
      c.ok(raw.includes('filename="b.png"'), '导出的处置文件名是新名字 b.png');
      c.ok(!/filename="a\.png"/.test(raw), '旧文件名 a.png 不再出现在处置头');
      c.ok(raw.includes('Content-ID: <' + fixedCid + '>'), 'Content-ID 头仍是原 cid');

      const parsed = DraftModel.importEml(eml);
      c.equal(parsed.state.resources[0].name, 'b.png', '导入后显示名为 b.png');
      c.equal(parsed.state.resources[0].cid, fixedCid, '导入后 cid 与重命名前一致');
      c.ok(parsed.state.htmlBody.includes('cid:' + fixedCid), '导入的正文仍引用原 cid');

      // 再次重命名也不产生身份漂移。
      parsed.renameResource(fixedCid, 'c.png');
      c.equal(parsed.state.resources[0].cid, fixedCid, '二次重命名 cid 仍稳定');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      // 材料 recovery 用例：首选边界 part-1 与正文 "contains part-1" 碰撞，必须改选。
      const collisionContent = enc.encode('contains part-1');
      const chosen = chooseBoundary([collisionContent], { preferred: 'part-1' });
      c.ok(chosen !== 'part-1', '碰撞时不能使用首选边界 part-1');
      c.ok(!chosen.includes('part-1'), '改选的边界不得复用碰撞串');
      const safe = chooseBoundary([enc.encode('clean body')], { preferred: 'part-1' });
      c.equal(safe, 'part-1', '无碰撞时首选边界可以直接使用');

      // 端到端：正文里写死 part-1，导出结构不得让任何边界与部件内容碰撞，且可重新导入。
      const model = new DraftModel();
      model.setHeaders({ to: 'team@example.com', subject: 'Boundary recovery' });
      model.setText('contains part-1 in the plain text body too');
      const r = model.addResource({ name: 'd.png', bytes: new Uint8Array([9]), mediaType: 'image/png' });
      model.setHtml('<p>contains part-1</p><p><img src="cid:' + r.cid + '"></p>');

      const eml = model.exportEml();
      const raw = dec.decode(eml);
      const bounds = boundariesOf(raw);
      c.equal(bounds.length, 3, 'mixed/alternative/related 三条边界都存在');
      c.equal(new Set(bounds).size, 3, '三条边界互不相同');
      for (const b of bounds) {
        c.equal(b.includes('part-1'), false, `边界 ${b} 避开了正文中的 part-1`);
      }
      // 部件内容（解码后）中不得出现任何一条边界串。
      const decodedAll = [model.state.textBody, model.state.htmlBody,
        ...model.state.resources.map((x) => Array.from(x.bytes).join(','))];
      for (const b of bounds) {
        for (const content of decodedAll) {
          c.equal(content.includes(b), false, `边界 ${b} 不出现在任何解码后的部件内容中`);
        }
      }

      const parsed = parseEml(eml);
      c.equal(parsed.htmlBody.includes('contains part-1'), true, '导入后 HTML 正文保留碰撞文本');
      c.equal(parsed.textBody.includes('contains part-1'), true, '导入后纯文本正文保留碰撞文本');
      c.equal(parsed.resources.length, 1, '碰撞恢复后资源仍可解析');
      c.equal(Array.from(parsed.resources[0].bytes), [9], '资源字节无损');

      // 解析器拒绝非本工具子集的草稿。
      let rejected = false;
      try {
        parseEml(enc.encode('Date: Wed, 01 Jan 2025 00:00:00 +0000' + CRLF +
          'Content-Type: text/plain' + CRLF + CRLF + 'x'));
      } catch { rejected = true; }
      c.equal(rejected, true, '只导入自身导出的头字段/结构子集');
    },
  },
];
