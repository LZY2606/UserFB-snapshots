import { parseHTML } from '../vendor/linkedom/worker.js';
export function installDOM() {
 const {window,document}=parseHTML('<html><body></body></html>');
 Object.assign(globalThis,{window,document,Node:window.Node,Element:window.Element,HTMLElement:window.HTMLElement,Event:window.Event});
 return {window,document};
}
