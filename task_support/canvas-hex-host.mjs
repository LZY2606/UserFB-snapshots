// Coloris uses canvas only to normalize CSS colors, never to draw pixels.
// This strict test-host adapter accepts the six-digit hex baseline inputs only.
// It is not a canvas renderer or a general CSS parser.
export function installHexCanvasHost(window) {
 const original=window.HTMLCanvasElement.prototype.getContext;
 window.HTMLCanvasElement.prototype.getContext=function(type){
  if(type!=='2d')throw Error('Only 2d color normalization is supported');
  let value='#000000';
  return {get fillStyle(){return value;},set fillStyle(next){
   if(next==='#000'){value='#000000';return;}
   if(!/^#[0-9a-f]{6}$/i.test(next))throw Error(`Unsupported baseline color: ${next}`);
   value=next.toLowerCase();
  }};
 };
 return ()=>{window.HTMLCanvasElement.prototype.getContext=original;};
}
