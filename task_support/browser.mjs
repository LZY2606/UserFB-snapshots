import {readFile} from 'node:fs/promises';
import vm from 'node:vm';
const source = await readFile(new URL('../src/postmate.js', import.meta.url), 'utf8');
function events(obj = {}) {
  const listeners = new Map();
  obj.addEventListener = (type, fn) => { if (!listeners.has(type)) listeners.set(type, new Set()); listeners.get(type).add(fn); };
  obj.removeEventListener = (type, fn) => listeners.get(type)?.delete(fn);
  obj.dispatch = (type, e) => { for (const fn of [...(listeners.get(type) || [])]) fn(e); };
  obj.listenerCount = type => listeners.get(type)?.size || 0;
  return obj;
}
export class Browser {
  constructor() {
    this.queue = []; this.frames = []; this.sent = []; this.timers = new Map(); this.serial = 0;
    this.host = events({Promise, location: new URL('https://host.example/app')});
    this.container = {appendChild: frame => {frame.parentNode = this.container;}, removeChild: frame => {frame.removed = true;}};
    this.document = {body: this.container, createElement: tag => {
      if (tag === 'a') { const a = {}; Object.defineProperty(a, 'href', {set: value => Object.assign(a, Object.fromEntries(['protocol','host','port','hostname','origin'].map(key => [key, new URL(value, this.host.location)[key]])))}); return a; }
      if (tag !== 'iframe') throw Error('Unsupported element ' + tag);
      const frame = events({classList: {add() {}}, src: ''});
      frame.contentWindow = {postMessage: (data, origin) => this.enqueue(frame, 'child', data, origin)};
      frame.parentProxy = {postMessage: (data, origin) => this.enqueue(frame, 'parent', data, origin)};
      this.frames.push(frame); return frame;
    }};
  }
  async module(window, document = this.document) {
    const context = vm.createContext({window, document, console, URL, Promise, Error,
      process: {env: {NODE_ENV: 'production'}}, setTimeout, clearTimeout,
      setInterval: fn => {const id = ++this.serial; this.timers.set(id, fn); return id;},
      clearInterval: id => this.timers.delete(id)});
    const m = new vm.SourceTextModule(source, {context}); await m.link(() => {throw Error('Unexpected import');}); await m.evaluate(); return m.namespace;
  }
  async init() {this.parentModule = await this.module(this.host); return this;}
  blank(frame, origin = frame.origin || 'https://child.example') {
    // A document with no Postmate.Model installed: used to prove that a
    // same-origin sibling cannot complete someone else's handshake.
    if (frame.documentWindow) this.dropFor(frame.documentWindow);
    frame.origin = origin;
    frame.documentWindow = events({Promise, parent: frame.parentProxy, location: new URL(origin)});
  }
  dropFor(windowObject) {
    // A navigating document stops receiving queued messages addressed to it.
    this.queue = this.queue.filter(p => p.target !== windowObject);
  }
  async child(frame, model, origin = 'https://child.example') {
    if (frame.documentWindow) this.dropFor(frame.documentWindow);
    frame.origin = origin;
    frame.documentWindow = events({Promise, parent: frame.parentProxy, location: new URL(origin)});
    const childModule = await this.module(frame.documentWindow);
    return {module: childModule, ready: new childModule.Postmate.Model(model), window: frame.documentWindow};
  }
  enqueue(frame, direction, data, targetOrigin) {
    const target = direction === 'parent' ? this.host : frame.documentWindow;
    const targetActualOrigin = direction === 'parent' ? this.host.location.origin : frame.origin;
    // Real window semantics: the event source is the sender window. A child
    // posts to its parent from the child window (contentWindow), and a parent
    // posts to the child from the parent window (the proxy the child sees as
    // window.parent). Keeping these distinct lets both sides bind a session to
    // the actual peer window.
    const packet = {frame, direction, target, targetOrigin, event: {
      data: structuredClone(data), origin: direction === 'parent' ? frame.origin : this.host.location.origin,
      source: direction === 'parent' ? frame.contentWindow : frame.parentProxy}};
    this.sent.push(packet);
    if (targetOrigin === '*' || targetOrigin === targetActualOrigin) this.queue.push(packet);
  }
  async flush(limit = 100) {
    for (let step = 0; step < limit; step++) {
      if (this.queue.length) { const p = this.queue.shift(); p.target.dispatch('message', p.event); }
      await Promise.resolve(); await Promise.resolve(); await Promise.resolve();
      if (!this.queue.length) {await new Promise(resolve => setImmediate(resolve)); if (!this.queue.length) return;}
    }
    throw Error('Message queue did not quiesce');
  }
  load(frame) {frame.dispatch('load', {target: frame});}
  retry() {for (const fn of [...this.timers.values()]) fn();}
  deliver(packet) {packet.target.dispatch('message', packet.event);}
  destroy(frame) {
    // Simulate the child document going away: no further messages reach it.
    this.queue = this.queue.filter(p => p.frame !== frame);
  }
}
