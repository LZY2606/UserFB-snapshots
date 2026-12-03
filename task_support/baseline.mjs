import {createInspector} from './host.mjs';
export async function baseline(c){
 const h=await createInspector();const {WI,manager,target}=h;
 const script=h.script({startLine:10,startColumn:7});
 const map=await h.map(script,{version:3,sources:['src/a.js'],sourcesContent:['const a=1;'],names:[],mappings:'KAIE,UAAA;;CAAA;AAAM'});
 const resource=map.resources[0];
 c.check(!!resource,'real SourceMapResource created');
 const url=resource.url;
 c.check(JSON.stringify(map.findGeneratedPosition(url,4,2))==='[0,5]','upstream inverse picks first generated location');
 c.check(map.findOriginalPosition(0,15)?.[1]===4,'forward mapping knows second location');
 const location=resource.createSourceCodeLocation(4,2);
 c.check(location.lineNumber===10&&location.columnNumber===12,'inline script origin applied by production resource');
 const breakpoint=new WI.JavaScriptBreakpoint(location,{condition:'x>0'});
 manager.addBreakpoint(breakpoint);
 c.check(target.calls.length===1&&target.calls[0].kind==='url','existing manager installs single URL binding');
 h.respond(0,'bp-1',[{scriptId:script.id,lineNumber:10,columnNumber:12}]);
 c.check(manager.breakpointForIdentifier('bp-1')===breakpoint,'real callback records protocol ownership');
 c.check(breakpoint.resolvedLocations.length===1,'real resolved location retained');
 manager.removeBreakpoint(breakpoint);
 c.check(target.calls.some(x=>x.kind==='remove'&&x.id==='bp-1'),'real removal reaches protocol');
 c.check(typeof map.findGeneratedPositions==='function'&&typeof manager.addSourceMapBreakpoint==='function','multi-position mapped breakpoint entry points are present');
 c.check(h.reportedErrors.length===0,'successful legacy path reports no internal errors');
 console.log('BASELINE_INSPECTOR inverse=0:5 forward=4:2 inline=10:12 installs=1 resolved=1 removed=1 multi-position=present');
}
