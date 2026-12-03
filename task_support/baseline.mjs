import assert from 'node:assert/strict';
import {createDOM} from './dom.mjs';
import Gantt from '../src/index.js';
createDOM();
const data = [
 {id:'A',name:'Design',start:'2026-12-01',end:'2026-12-02',progress:25},
 {id:'B',name:'Build',start:'2026-12-03',end:'2026-12-04',dependencies:['A'],progress:50},
 {id:'C',name:'Review',start:'2026-12-03',end:'2026-12-03',dependencies:['A'],progress:0},
 {id:'D',name:'Ship',start:'2026-12-07',end:'2026-12-07',dependencies:['B','C'],progress:0},
];
const chart = new Gantt('#chart',data,{view_mode:'Day',ignore:['weekend'],infinite_padding:false,scroll_to:'start'});
await Promise.resolve();
assert.equal(chart.bars.length,4);
assert.equal(chart.arrows.length,4);
assert.deepEqual(chart.dependency_map.A,['B','C']);
assert.deepEqual(chart.get_all_dependent_tasks('A'),['B','C']);
assert.equal(chart.get_bar('B').$bar.getWidth(),2*chart.config.column_width);
assert.equal(chart.get_bar('B').$bar_progress.getWidth(),chart.config.column_width);
console.log('ORIGINAL_GANTT_RENDER_OK bars=4 arrows=4 B_work_width=2 B_progress=50%');
const before = chart.get_task('B')._start.getTime();
chart.update_task('A',{start:'2026-12-04'});
assert.equal(chart.get_task('A').start,'2026-12-04');
assert.equal(chart.get_task('A')._start.getDate(),1);
assert.equal(chart.get_task('B')._start.getTime(),before);
assert.equal(typeof chart.schedule_tasks,'undefined');
console.log('ORIGINAL_GAP_WITNESS update_task_changes_public_start_only successor_unchanged schedule_tasks_absent');
