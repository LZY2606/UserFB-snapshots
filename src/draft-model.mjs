// 草稿领域模型：资源以独立 Content-ID 为身份，文件名只是可改的展示属性。
// 纯 ES module，浏览器与 Node 测试共用。

import { buildEml, parseEml, extractReferencedCids, toBase64, fromBase64 } from './mime.mjs';
import { sanitizeHtml } from './sanitize.mjs';

function newCid() {
  if (globalThis.crypto?.randomUUID) return 'img-' + globalThis.crypto.randomUUID();
  const buf = new Uint8Array(16);
  globalThis.crypto.getRandomValues(buf);
  const h = Array.from(buf, (b) => b.toString(16).padStart(2, '0')).join('');
  return `img-${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16)}`;
}

// 匹配引用某个 cid 的 <img> 元素整体（清洗后的 HTML 属性值带双引号，兼容单引号/无引号输入）。
function imgTagPattern(cid) {
  const esc = cid.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
  return new RegExp(
    `<img\\b[^>]*?src\\s*=\\s*("cid:${esc}"|'cid:${esc}'|cid:${esc}(?=[\\s>]))[^>]*?\\/?>`,
    'gi');
}

export class DraftModel {
  constructor(state) {
    this.state = state || {
      to: '', subject: '', textBody: '', htmlBody: '', resources: [],
    };
    if (!Array.isArray(this.state.resources)) this.state.resources = [];
  }

  // 本地选择的文件加入草稿。同名文件也会各自获得独立 cid，互不覆盖。
  addResource({ name, bytes, mediaType = 'application/octet-stream', role = 'inline' }) {
    if (!name || typeof name !== 'string') throw new Error('资源缺少文件名');
    const data = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    const cid = newCid();
    const resource = {
      cid,
      name,
      mediaType: String(mediaType || 'application/octet-stream'),
      bytes: data,
      role: role === 'attachment' ? 'attachment' : 'inline',
      addedAt: Date.now(),
    };
    this.state.resources.push(resource);
    return resource;
  }

  getResource(cid) {
    return this.state.resources.find((r) => r.cid === cid) || null;
  }

  // 重命名只改展示名；正文按 cid 关联，引用不受影响。
  renameResource(cid, newName) {
    const r = this.getResource(cid);
    if (!r) throw new Error('找不到资源: ' + cid);
    if (!newName || typeof newName !== 'string') throw new Error('新文件名不合法');
    r.name = newName;
    return r;
  }

  setRole(cid, role) {
    const r = this.getResource(cid);
    if (!r) throw new Error('找不到资源: ' + cid);
    r.role = role === 'attachment' ? 'attachment' : 'inline';
    return r;
  }

  // 列出某资源在正文中的引用位置（img 元素）。
  findReferences(cid) {
    const html = this.state.htmlBody;
    const re = imgTagPattern(cid);
    const refs = [];
    let m;
    while ((m = re.exec(html)) !== null) {
      const line = html.slice(0, m.index).split('\n').length;
      const lineStart = html.lastIndexOf('\n', m.index) + 1;
      const lineEndIdx = html.indexOf('\n', m.index);
      const lineText = html.slice(lineStart, lineEndIdx < 0 ? html.length : lineEndIdx);
      refs.push({
        cid,
        index: m.index,
        length: m[0].length,
        line,
        snippet: lineText.trim().slice(0, 160),
        outerHtml: m[0],
      });
    }
    return refs;
  }

  referencedCids() {
    return new Set(extractReferencedCids(this.state.htmlBody));
  }

  // 删除资源：仍被正文引用时必须先确认；确认后连同对应 img 元素一起移除。
  // 返回 {removed, blocked, references}。
  removeResource(cid, { confirm = false } = {}) {
    const r = this.getResource(cid);
    if (!r) return { removed: false, blocked: false, references: [], reason: 'not-found' };
    const references = this.findReferences(cid);
    if (references.length > 0 && !confirm) {
      return { removed: false, blocked: true, references };
    }
    if (references.length > 0) {
      this.state.htmlBody = this.state.htmlBody.replace(imgTagPattern(cid), '');
    }
    this.state.resources = this.state.resources.filter((x) => x.cid !== cid);
    return { removed: true, blocked: false, references };
  }

  // 在正文光标处插入图片引用；HTML 先过白名单清洗。
  insertImageReference(cid, { alt = '' } = {}) {
    if (!this.getResource(cid)) throw new Error('找不到资源: ' + cid);
    const safeAlt = String(alt).replace(/"/g, '&quot;');
    this.state.htmlBody += `\n<p><img src="cid:${cid}" alt="${safeAlt}" /></p>`;
    this.state.htmlBody = sanitizeHtml(this.state.htmlBody);
  }

  setHtml(html) {
    this.state.htmlBody = sanitizeHtml(html);
  }

  setText(text) {
    this.state.textBody = String(text ?? '');
  }

  setHeaders({ to, subject }) {
    if (to !== undefined) this.state.to = String(to);
    if (subject !== undefined) this.state.subject = String(subject);
  }

  exportEml() {
    return buildEml(this.state);
  }

  // 重新导入本构建器自己生成的草稿；保留原 cid，因此两个同名资源仍然分得开。
  static importEml(input) {
    const parsed = parseEml(input);
    const model = new DraftModel({
      to: parsed.to,
      subject: parsed.subject,
      textBody: parsed.textBody,
      htmlBody: parsed.htmlBody,
      resources: parsed.resources.map((r) => ({ ...r, addedAt: Date.now() })),
    });
    return model;
  }

  // 浏览器 localStorage 持久化（字节以 Base64 存放）。
  toJSON() {
    return {
      ...this.state,
      resources: this.state.resources.map((r) => ({
        ...r,
        bytes: toBase64(r.bytes),
        bytesEncoding: 'base64',
      })),
    };
  }

  static fromJSON(obj) {
    const state = {
      ...obj,
      resources: (obj.resources || []).map((r) => ({
        ...r,
        bytes: r.bytesEncoding === 'base64' ? fromBase64(r.bytes) : new Uint8Array(r.bytes),
      })),
    };
    return new DraftModel(state);
  }
}
