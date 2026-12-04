import '../view.js'
import * as CFI from '../epubcfi.js'
export async function run(check) {
    const view=document.createElement('foliate-view')
    document.body.append(view)
    const text=Array.from({length:90},(_,i)=>`<p id="p${i}">Paragraph ${i}: The reader follows actual text through columns. 文字定位与分页。 אבגדה וזחטי. ${'More readable words. '.repeat(14)}</p>`).join('')
    const url=URL.createObjectURL(new Blob([`<!doctype html><html><head><style>body{font:20px/1.6 serif}p{margin:0 0 16px}</style></head><body>${text}</body></html>`],{type:'text/html'}))
    await view.open({dir:'ltr',metadata:{language:'en'},sections:[{id:'chapter',load:()=>url,unload(){}}]})
    let latest
    view.addEventListener('relocate',event=>latest=event.detail)
    await view.goTo(0)
    await new Promise(resolve=>setTimeout(resolve,120))
    await check.group('layout',async()=>{
        const contents=view.renderer.getContents()
        check.equal(contents.length,1,'one real iframe chapter')
        check.ok(contents[0].doc.querySelector('#p80'),'chapter DOM loaded')
        check.ok(view.renderer.pages>3,'CSS columns actually paginate')
        check.ok(latest?.range?.toString().length>0,'public relocate has real text range')
        const first=latest.cfi
        await view.next()
        check.ok(latest.cfi!==first,'next changes real location')
    })
    await check.group('cfi',async()=>{
        const {doc}=view.renderer.getContents()[0]
        const node=doc.querySelector('#p10').firstChild
        const range=doc.createRange();range.setStart(node,2);range.setEnd(node,12)
        const cfi=view.getCFI(0,range)
        const result=view.resolveCFI(cfi).anchor(doc)
        check.equal(result.toString(),range.toString(),'CFI round trip text')
        check.equal([result.startOffset,result.endOffset],[2,12],'CFI offsets')
        await view.renderer.scrollToAnchor(range)
        check.ok(latest.range.startContainer.ownerDocument===doc,'relocation owns loaded chapter')
        check.ok(CFI.compare(cfi,cfi)===0,'production CFI comparator')
    })
    await check.group('starting-gap',async()=>{
        check.ok(!('visibleRanges' in latest),'upstream lacks fragment output')
        check.ok(!('visibleCFIs' in latest),'upstream lacks fragment CFIs')
        const before=latest.cfi
        view.style.width='620px'
        view.renderer.render()
        await new Promise(resolve=>setTimeout(resolve,120))
        check.ok(typeof latest.cfi==='string' && latest.cfi.length>0,'existing reflow position remains valid')
        check.ok(typeof before==='string','starting location exists')
    })
    view.close();view.remove();URL.revokeObjectURL(url)
}
