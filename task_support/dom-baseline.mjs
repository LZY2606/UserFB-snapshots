// Real DOM/Range/TreeWalker with explicitly supplied rectangle measurements.
// This exercises production functions, not a browser layout engine.
import { Window } from './dom/node_modules/happy-dom/lib/index.js'
import { readFileSync } from 'node:fs'
import vm from 'node:vm'
import { makeCheck } from './check.js'
const window=new Window()
for (const name of ['window','document','Node','NodeFilter','Range','DOMRect','HTMLElement',
    'CustomEvent','Event','EventTarget','customElements','ResizeObserver','MutationObserver'])
    globalThis[name]=name==='window'?window:window[name]
globalThis.matchMedia=window.matchMedia.bind(window)
globalThis.getComputedStyle=window.getComputedStyle.bind(window)
const source=readFileSync(new URL('../paginator.js',import.meta.url),'utf8')
const context=vm.createContext({NodeFilter:window.NodeFilter,HTMLElement:window.HTMLElement,
    DOMRect:window.DOMRect,customElements:{define(){}},console})
// Export-only instrumentation leaves every production function body unchanged.
const module=new vm.SourceTextModule(source+'\nexport { getVisibleRange as baselineVisibleRange };',{context})
await module.link(()=>{throw Error('unexpected paginator dependency')})
await module.evaluate()
const visible=module.namespace.baselineVisibleRange
await import('../view.js')
const check=makeCheck(['visible-range','cfi-roundtrip','starting-gap'])
const doc=window.document
doc.body.innerHTML='abcdefghijklmnopqrst<script>secret()</script>'
const text=doc.body.firstChild
const rect=(a,b)=>new window.DOMRect(a,0,b-a,20)
// Main/p straddle the viewport so the real TreeWalker descends to text.
for(const el of doc.querySelectorAll('main,p'))el.getBoundingClientRect=()=>rect(-10,210)
window.Range.prototype.getBoundingClientRect=function(){
    if(this.startContainer===text&&this.endContainer===text)
        return rect(this.startOffset*10,this.endOffset*10)
    return rect(-10,210)
}
window.Range.prototype.getClientRects=function(){return [this.getBoundingClientRect()]}
await check.group('visible-range',async()=>{
    const range=visible(doc,50,100,x=>x)
    check.equal(range.toString(),'fghij','production bisect clips ordinary monotonic text')
    check.equal([range.startOffset,range.endOffset],[5,10],'actual DOM range offsets')
    check.ok(range.startContainer===text,'actual TreeWalker selects original text node')
    check.ok(!range.toString().includes('secret'),'script subtree excluded')
})
await check.group('cfi-roundtrip',async()=>{
    const view=doc.createElement('foliate-view');view.book={sections:[{id:'c1'}]}
    const range=doc.createRange();range.setStart(text,3);range.setEnd(text,9)
    const cfi=view.getCFI(0,range)
    const resolved=view.resolveCFI(cfi)
    const back=resolved.anchor(doc)
    check.equal(resolved.index,0,'View resolves section identity')
    check.equal(back.toString(),'defghi','public View CFI round trip')
    check.equal([back.startOffset,back.endOffset],[3,9],'UTF-16 offsets retained')
    check.ok(back.startContainer===text,'original node identity')
})
await check.group('starting-gap',async()=>{
    const range=visible(doc,50,100,x=>x)
    check.ok(range instanceof window.Range,'upstream returns one Range')
    check.ok(!Array.isArray(range),'not a list of visible fragments')
    check.ok(source.includes('const detail = { reason, range, index }'),'production relocation shape witness')
    const viewSource=readFileSync(new URL('../view.js',import.meta.url),'utf8')
    check.ok(!viewSource.includes('visibleCFIs'),'public View has no fragment CFI output')
})
console.log(JSON.stringify({ok:true,groups:check.finish(),scope:'real DOM and explicit monotonic rects; no browser CSS layout'}))
console.log('READER_DOM_BASELINE_OK')
await window.happyDOM.close()
