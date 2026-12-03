const path = require('node:path');
const fs = require('node:fs');
const vm = require('node:vm');
const root = path.resolve(__dirname, '..');
const runtime = root;
const {parseHTML} = require(path.join(runtime,'node_modules/linkedom'));
// LinkeDOM supplies real DOM trees and event listeners, without layout or native input.
const {window} = parseHTML('<html><head></head><body><div id="map"></div></body></html>');
Object.defineProperty(global, 'navigator', {value:{userAgent:'node',platform:'Linux'},configurable:true});
window.screen = {deviceXDPI:1,logicalXDPI:1};
window.getComputedStyle = el => el.style;
window.scrollTo = () => {};
window.devicePixelRatio = 1;
window.requestAnimationFrame = fn => setTimeout(fn,0);
window.cancelAnimationFrame = clearTimeout;
const d=window.document;
const makeNS=d.createElementNS.bind(d);
d.createElementNS=(ns,name)=>{const el=makeNS(ns,name); if(name==='svg')el.createSVGRect=()=>({}); return el;};
global.window=window; global.document=d; global.navigator=window.navigator;
global.Element=window.Element; global.HTMLElement=window.HTMLElement; global.SVGElement=window.SVGElement;
const L = require(path.join(runtime,'node_modules/leaflet'));
global.L=L;
const deps=require(path.join(root,'build/deps.js')).deps;
for(const spec of Object.values(deps))for(const file of spec.src)vm.runInThisContext(fs.readFileSync(path.join(root,'src',file),'utf8'),{filename:file});

function makeMap() {
 const container=d.createElement('div'); d.body.appendChild(container);
 Object.defineProperties(container,{clientWidth:{value:800},clientHeight:{value:600}});
 return L.map(container,{crs:L.CRS.Simple,zoomAnimation:false,fadeAnimation:false,markerZoomAnimation:false,trackResize:false}).setView([5,5],3);
}
module.exports={L,window,document:d,makeMap};
