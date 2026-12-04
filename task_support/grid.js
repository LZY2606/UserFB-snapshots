const {Vector}=require('../node/linear-algebra/linear-algebra.js');
module.exports=function grid(n=9,fold=false){
 const v=[],f=[];
 for(let y=0;y<n;y++)for(let x=0;x<n;x++){
  const u=(x-(n-1)/2)/(n-1),w=(y-(n-1)/2)/(n-1);
  v.push(fold?new Vector(Math.sin(2*u)/2,w,(1-Math.cos(2*u))/2):new Vector(u,w,0));
 }
 for(let y=0;y<n-1;y++)for(let x=0;x<n-1;x++){
  const i=y*n+x; f.push(i,i+1,i+n+1,i,i+n+1,i+n);
 }
 return {v,f};
};
