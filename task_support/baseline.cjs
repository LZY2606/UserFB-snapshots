const assert=require('node:assert/strict');const {load}=require('./load.cjs');
function main(){
 const {calendar:c,dayCandidates:day,json}=load({useLocalStorageForEvents:false});
 assert(c.addEvent({id:'daily',title:'Daily review',from:'2025-03-07T09:00:00Z',to:'2025-03-07T09:30:00Z',repeatEvery:1},false,false,false));
 assert(c.addEvent({id:'weekly',title:'Weekly review',from:'2025-03-07T12:00:00Z',to:'2025-03-07T12:45:00Z',repeatEvery:2},false,false,false));
 assert(c.addEvent({id:'one',title:'One-off',from:'2025-03-08T10:00:00Z',to:'2025-03-08T10:15:00Z'},false,false,false));
 const daily=day(new Date('2025-03-08T12:00:00Z'));
 assert.deepEqual(Array.from(daily,x=>x.id).sort(),['daily','one']);
 assert.equal(daily.find(e=>e.id==='daily').from.toISOString(),'2025-03-07T09:00:00.000Z');
 const weekly=day(new Date('2025-03-14T12:00:00Z'));assert.deepEqual(Array.from(weekly,x=>x.id).sort(),['daily','weekly']);
 const replacement={id:'one',title:'Moved',from:'2025-03-08T11:00:00Z',to:'2025-03-08T11:15:00Z'};
 assert(c.updateEvent('one',replacement,false,false));assert.equal(c.getEvent('one').from.getTime(),Date.parse('2025-03-08T11:00:00Z'));
 const copy=load({useLocalStorageForEvents:false});copy.calendar.addEvents(copy.json(JSON.parse(JSON.stringify(c.getEvents()))),false,false,false);
 assert.equal(copy.calendar.getEvents().length,3);assert.equal(copy.calendar.getEvent('weekly').repeatEvery,2);
 assert(c.removeEvent('one',false,false));assert.equal(c.getEvents().length,2);assert.equal(copy.calendar.getEvents().length,3);
 // Runtime tz database probe; not an implementation of local-to-instant mapping.
 const fmt=new Intl.DateTimeFormat('en-GB',{timeZone:'America/New_York',hour:'2-digit',minute:'2-digit',hourCycle:'h23'});
 assert.equal(fmt.format(new Date('2025-11-02T05:30:00Z')),'01:30');assert.equal(fmt.format(new Date('2025-11-02T06:30:00Z')),'01:30');
 console.log('BASELINE_OK day-candidates=2 weekly-candidates=2 json-events=3 updated-epoch=1741431600000');
}
if(require.main===module)try{main();}catch(e){console.error(e);process.exitCode=1;}module.exports=main;
