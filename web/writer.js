// 第二个写入标签：持有连接制造阻塞，并提供写入/升级动作制造竞态。
// 通过 BroadcastChannel 向检查器上报自己是否正持有连接（阻塞来源识别）。

const DEMO_DB = 'offline-demo';
const CHANNEL = 'idb-inspector-peers';
const TAB_ID = crypto.randomUUID();

const $ = (id) => document.getElementById(id);
const logEl = $('log');
function log(message) {
  const line = `${new Date().toLocaleTimeString()}  ${message}`;
  logEl.textContent = `${line}\n${logEl.textContent}`;
}

const channel = new BroadcastChannel(CHANNEL);
let heldDB = null;
let holdsConnection = false;

function announce(type = 'hello') {
  channel.postMessage({ from: TAB_ID, role: 'writer', type, holdsConnection });
}
channel.onmessage = (event) => {
  const msg = event.data;
  if (!msg || msg.from === TAB_ID) return;
  if (msg.type === 'ping') announce('hello');
};
window.addEventListener('beforeunload', () => {
  try { heldDB?.close(); } catch { /* ignore */ }
  announce('leave');
});

function setHeld(db) {
  heldDB = db;
  holdsConnection = Boolean(db);
  $('conn').textContent = db
    ? `正持有 ${DEMO_DB} 连接（name=${db.name}, version=${db.version}）。\n此状态会阻塞检查器的升级 / 删库请求。`
    : '未连接。';
  announce('hello');
}

function openRaw(name, version, upgrade) {
  return new Promise((resolve, reject) => {
    const req = indexedDB.open(name, version);
    req.onupgradeneeded = () => upgrade?.(req.result, req.transaction);
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error);
  });
}

function write(mutator) {
  if (!heldDB) throw new Error('请先“打开并持有连接”。');
  return new Promise((resolve, reject) => {
    const tx = heldDB.transaction('sessions', 'readwrite');
    mutator(tx.objectStore('sessions'));
    tx.oncomplete = () => resolve();
    tx.onerror = () => reject(tx.error);
    tx.onabort = () => reject(tx.error);
  });
}

async function hold() {
  if (heldDB) return;
  // 若库不存在则按 v1 建立演示结构
  const db = await openRaw(DEMO_DB, 1, (d) => {
    if (!d.objectStoreNames.contains('sessions')) d.createObjectStore('sessions');
    if (!d.objectStoreNames.contains('logs')) d.createObjectStore('logs');
  });
  setHeld(db);
  log('已打开并持有连接，开始充当潜在阻塞来源。');
}

function release() {
  if (!heldDB) return;
  heldDB.close();
  setHeld(null);
  log('已关闭连接，阻塞解除。');
}

async function putRecord() {
  const key = $('w-key').value.trim();
  let value;
  try {
    value = JSON.parse($('w-value').value);
  } catch {
    value = $('w-value').value;
  }
  await write((store) => store.put(value, key));
  log(`写入键 ${key}`);
}

async function deleteRecord() {
  const key = $('w-key').value.trim();
  await write((store) => store.delete(key));
  log(`删除键 ${key}`);
}

async function updateAtoV2() {
  await write((store) => store.put({ session: 'a', note: '测试会话 A', updatedAt: 'v2' }, 'a'));
  log('已把 a 的 updatedAt 改为 v2（检查器重验应拦截）。');
}

async function upgradeFromHere() {
  // 本标签自己持有的旧连接也会阻塞升级，先释放再升级，然后重新持有。
  const hadConnection = Boolean(heldDB);
  if (hadConnection) release();
  const current = await new Promise((resolve, reject) => {
    const req = indexedDB.open(DEMO_DB);
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error);
  });
  const nextVersion = current.version + 1;
  current.close();
  const upgraded = await openRaw(DEMO_DB, nextVersion, (d) => {
    if (!d.objectStoreNames.contains(`store-v${nextVersion}`)) {
      d.createObjectStore(`store-v${nextVersion}`);
    }
  });
  log(`数据库已由本标签升级到 v${nextVersion}。`);
  upgraded.close();
  if (hadConnection) await hold();
}

$('hold').addEventListener('click', () => hold().catch((e) => log(e.message)));
$('release').addEventListener('click', release);
$('w-put').addEventListener('click', () => putRecord().catch((e) => log(e.message)));
$('w-delete').addEventListener('click', () => deleteRecord().catch((e) => log(e.message)));
$('w-update-a').addEventListener('click', () => updateAtoV2().catch((e) => log(e.message)));
$('w-upgrade').addEventListener('click', () => upgradeFromHere().catch((e) => log(e.message)));

announce('hello');
log('写入标签已就绪。');
