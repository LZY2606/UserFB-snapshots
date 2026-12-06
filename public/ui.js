/** ui.js —— 两个页面共用的轻量 DOM/日志/toast 工具。 */

export function $(selector, root = document) {
  const el = root.querySelector(selector);
  if (!el) throw new Error(`缺少元素: ${selector}`);
  return el;
}

export function $$(selector, root = document) {
  return [...root.querySelectorAll(selector)];
}

export function el(tag, attrs = {}, children = []) {
  const node = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k === 'class') node.className = v;
    else if (k === 'html') node.innerHTML = v;
    else if (k.startsWith('on') && typeof v === 'function') node.addEventListener(k.slice(2).toLowerCase(), v);
    else if (v !== null && v !== undefined && v !== false) node.setAttribute(k, String(v));
  }
  for (const child of [].concat(children)) {
    if (child === null || child === undefined || child === false) continue;
    node.appendChild(typeof child === 'string' ? document.createTextNode(child) : child);
  }
  return node;
}

export function createLogger(listEl) {
  return function log(message, level = 'info') {
    const line = el('div', { class: `log-line log-${level}` }, [
      el('span', { class: 'log-time' }, new Date().toLocaleTimeString('zh-CN', { hour12: false }) +
        '.' + String(new Date().getMilliseconds()).padStart(3, '0')),
      el('span', { class: 'log-msg' }, message),
    ]);
    listEl.appendChild(line);
    while (listEl.children.length > 500) listEl.removeChild(listEl.firstChild);
    listEl.scrollTop = listEl.scrollHeight;
    // 同时输出到控制台，便于 CDP 回放采集。
    const fn = level === 'error' ? console.error : level === 'warn' ? console.warn : console.log;
    fn(`[inspector-log:${level}] ${message}`);
  };
}

export function createToast(hostEl) {
  return function toast(message, kind = 'info', timeout = 3600) {
    const node = el('div', { class: `toast ${kind}` }, message);
    hostEl.appendChild(node);
    setTimeout(() => {
      node.style.transition = 'opacity .25s';
      node.style.opacity = '0';
      setTimeout(() => node.remove(), 260);
    }, timeout);
  };
}

/** 给按钮绑定 busy 态：运行期间禁用并显示 spinner，结束恢复。 */
export async function withBusy(button, fn) {
  if (button.dataset.busy === '1') return;
  button.dataset.busy = '1';
  button.classList.add('busy');
  button.disabled = true;
  try {
    return await fn();
  } finally {
    button.dataset.busy = '0';
    button.classList.remove('busy');
    button.disabled = false;
  }
}

export function setText(selector, text) {
  const node = typeof selector === 'string' ? $(selector) : selector;
  node.textContent = text;
}
