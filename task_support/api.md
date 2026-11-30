CSG.prototype.createAreaProfile(normal:[number,number,number]) 返回拥有数据的对象，有 segments（按高度排序，元素 {from,to,coefficients:[c0,c1,c2]}，面积多项式自 from 起算）、area(height,side="above") 和 volume(lo,hi)。非法零法线抛错。
固定探针位于 fixed_probe.mjs。
