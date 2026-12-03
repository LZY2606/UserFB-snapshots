// Explicit offline DOM/Canvas host. Production predraw, drawGraph, renderGraph,
// dataset/axis/layout and zoom methods are never replaced. Paint calls are
// recorded without producing browser pixels, font metrics or native events.
function element(tag = 'div') {
  const el = {tagName: tag.toUpperCase(), style: {}, children: [],
    width: 600, height: 400, offsetWidth: 600, offsetHeight: 400,
    addEventListener() {}, removeEventListener() {},
    appendChild(child) {this.children.push(child); child.parentNode = this; return child;},
    removeChild(child) {this.children = this.children.filter(x => x !== child); child.parentNode = null;},
    getBoundingClientRect() {return {left: 0, top: 0, right: 600, bottom: 400, width: 600, height: 400};},
    setAttribute(name, value) {this[name] = value;},
  };
  return el;
}
const documentHost = {readyState: 'loading', addEventListener() {}, removeEventListener() {},
  createElement: element, body: element('body'), documentElement: element('html')};
globalThis.document = documentHost;
globalThis.window = {addEventListener() {}, removeEventListener() {}, document: documentHost,
  getComputedStyle(el) {return el.style;}};
const {default: Dygraph} = await import('../src/dygraph.js');
const {default: Options} = await import('../src/dygraph-options.js');
const {default: Layout} = await import('../src/dygraph-layout.js');
const {default: Defaults} = await import('../src/dygraph-default-attrs.js');

export {Dygraph};
function canvasHost(calls) {
  const canvas = element('canvas');
  const context = {canvas, measureText(text) {return {width: String(text).length * 6};}};
  for (const name of ['beginPath','closePath','rect','clip','save','restore','clearRect',
    'moveTo','lineTo','stroke','fill','arc','fillRect','strokeRect','setLineDash',
    'translate','rotate','scale','fillText','strokeText','bezierCurveTo','quadraticCurveTo']) {
    context[name] = (...args) => {calls.push({name, args});};
  }
  canvas.getContext = type => {if (type !== '2d') throw Error('Only 2d host supported'); return context;};
  return {canvas, context};
}
export function makeModel(data, options = {}) {
  const g = Object.create(Dygraph.prototype);
  g.attrs_ = {...Defaults, labels: options.labels || ['x','A','B'], visibility: []};
  g.user_attrs_ = Dygraph.copyUserAttrs_(options);
  g.rawData_ = data;
  g.width_ = 600; g.height_ = 400;
  g.graphDiv = element(); g.maindiv_ = element();
  g.layout_ = new Layout(g);
  g.attributes_ = new Options(g);
  g.dateWindow_ = options.dateWindow || null;
  g.rollPeriod_ = 1;
  g.eventListeners_ = {}; g.plugins_ = [];
  g.datasetIndex_ = []; g.readyFns_ = [];
  g.is_initial_draw_ = true; g.lastRow_ = -1; g.selPoints_ = [];
  g.hostPaintCalls_ = []; g.hostHiddenPaintCalls_ = [];
  const interactive = canvasHost(g.hostPaintCalls_);
  const hidden = canvasHost(g.hostHiddenPaintCalls_);
  g.canvas_ = interactive.canvas; g.canvas_ctx_ = interactive.context;
  g.hidden_ = hidden.canvas; g.hidden_ctx_ = hidden.context;
  // Constructor-owned host fields above are fixture data; execute the original
  // production entry so future implementation choices remain observable.
  g.predraw_();
  return g;
}
export function recompute(g, rebuildAxes = true) {
  if (rebuildAxes) g.predraw_(); else g.drawGraph_();
  return g.layout_;
}
