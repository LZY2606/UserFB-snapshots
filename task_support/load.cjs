const vm=require('node:vm'),fs=require('node:fs'),path=require('node:path');
const initMarker='        if ( isDefinedString( _parameter_ElementID ) || isDefinedDOMElement( _parameter_ElementID ) ) {';
// The original constructor only builds options after finding a DOM mount.
// This bridge initializes the same options and exposes its actual day collector,
// without replacing event storage, date operations or recurrence code.
function load(options={}){
 const context={console,Date,Intl,Math,setTimeout,clearTimeout,setInterval,clearInterval,document:{},window:{},navigator:{language:'en-US',userAgent:'Node'}};
 context.window.navigator=context.navigator;vm.createContext(context);
 let source=fs.readFileSync(path.join(__dirname,'../src/calendar.js'),'utf8');
 if(source.split(initMarker).length!==2)throw Error('production initialization marker changed; update boundary bridge');
 source=source.replace(initMarker,`        buildDefaultOptions( options || {} );
        _that.__taskSupport = {
            dayCandidates: function(date) { var rows=[]; getFullDayViewOrderedEvents(date,rows); return rows; },
            repeatTypes: _enum_RepeatType
        };
`+initMarker);
 vm.runInContext(source,context,{filename:'src/calendar.js'});
 const json=value=>vm.runInContext('JSON.parse('+JSON.stringify(JSON.stringify(value))+')',context);
 context.__loadOptions=json(options);
 const calendar=vm.runInContext('new calendarJs(null,__loadOptions)',context);
 return {calendar,dayCandidates:calendar.__taskSupport.dayCandidates,json,context};
}
module.exports={load};
