// Tiny stored ZIP fixture; no ZIP or DOM package is needed.
export function zip(entries){
  function crc32(b){let c=0xffffffff;for(const x of b){c^=x;for(let j=0;j<8;j++)c=(c>>>1)^((c&1)?0xedb88320:0)}return(c^0xffffffff)>>>0}
  const parts=[],central=[];let offset=0;
  for(const [name,value] of Object.entries(entries)){
    const n=Buffer.from(name),data=Buffer.from(value),crc=crc32(data),h=Buffer.alloc(30),c=Buffer.alloc(46);
    h.writeUInt32LE(0x04034b50);h.writeUInt16LE(20,4);h.writeUInt32LE(crc,14);h.writeUInt32LE(data.length,18);h.writeUInt32LE(data.length,22);h.writeUInt16LE(n.length,26);
    c.writeUInt32LE(0x02014b50);c.writeUInt16LE(20,4);c.writeUInt16LE(20,6);c.writeUInt32LE(crc,16);c.writeUInt32LE(data.length,20);c.writeUInt32LE(data.length,24);c.writeUInt16LE(n.length,28);c.writeUInt32LE(offset,42);
    parts.push(h,n,data);central.push(c,n);offset+=h.length+n.length+data.length;
  }
  const cd=Buffer.concat(central),end=Buffer.alloc(22);end.writeUInt32LE(0x06054b50);end.writeUInt16LE(central.length/2,8);end.writeUInt16LE(central.length/2,10);end.writeUInt32LE(cd.length,12);end.writeUInt32LE(offset,16);
  return Buffer.concat([...parts,cd,end]);
}
export function manual(){
  const page=s=>`<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Manual</title></head><body>${s}</body></html>`;
  return zip({
    'mimetype':'application/epub+zip',
    'META-INF/container.xml':'<container><rootfiles><rootfile full-path="OPS/book.opf"/></rootfiles></container>',
    'OPS/book.opf':'<package><metadata><title>Offline Manual</title><creator>Documentation</creator><language>en</language></metadata><manifest><item id="a" href="text/a.xhtml" media-type="application/xhtml+xml"/><item id="b" href="text/b.xhtml" media-type="application/xhtml+xml"/><item id="n" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/></manifest><spine><itemref idref="a"/><itemref idref="b"/></spine></package>',
    'OPS/nav.xhtml':'<html><body><nav><ol><li><a href="text/a.xhtml">Install</a></li><li><a href="text/b.xhtml">Operate</a></li><li><a href="text/b.xhtml#warn">Operate warning</a></li></ol></nav></body></html>',
    'OPS/text/a.xhtml':page('<h1 id="start">Install</h1><p id="warn">Installation warning</p><p><a id="plain" href="b.xhtml">Next file</a> <a id="cross" href="b.xhtml#warn">Other warning</a> <a id="local" href="#warn">This warning</a></p><p><img src="../img/x.svg" alt="diagram"/></p>'),
    'OPS/text/b.xhtml':page('<h1 id="start">Operate</h1><p id="warn">Operation warning</p><p><a href="a.xhtml#warn">Back to install</a></p>'),
    'OPS/img/x.svg':'<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24"><rect width="24" height="24" fill="red"/></svg>'
  });
}
