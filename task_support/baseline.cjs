const assert=require('node:assert/strict');
const {HyperFormula}=require('../.task-build/index.js');
const opts={licenseKey:'gpl-v3',useColumnIndex:true};
const cell=(col,row=0,sheet=0)=>({sheet,col,row});
let assertions=0;
const eq=(actual,expected)=>{assert.deepEqual(actual,expected);assertions++;};
const cycle=HyperFormula.buildFromArray([['=(B1+1)/2','=(A1+1)/2','=A1+B1']],opts);
eq(cycle.getCellValue(cell(0)).type,'CYCLE');
eq(cycle.getCellValue(cell(1)).type,'CYCLE');
eq(cycle.getCellValue(cell(2)).type,'CYCLE');
cycle.setCellContents(cell(1),2);
eq(cycle.getCellValue(cell(0)),1.5);
eq(cycle.getCellValue(cell(2)),3.5);
cycle.setCellContents(cell(1),'=(A1+1)/2');
eq(cycle.getCellValue(cell(0)).type,'CYCLE');
cycle.destroy();
const hf=HyperFormula.buildFromArray([
 [2,1,'=SUM(A1:A2)','=SUMIF(B1:B2,">0",A1:A2)','=MATCH(5,C1:C2,0)','=SUMIFS(A1:A2,B1:B2,">0")'],
 [3,0,'=A1*2'],
 [4,1,'=SUM(A1:A3)']
],opts);
eq(hf.getCellValue(cell(2)),5);eq(hf.getCellValue(cell(3)),2);eq(hf.getCellValue(cell(4)),1);eq(hf.getCellValue(cell(5)),2);eq(hf.getCellValue(cell(2,2)),9);
const changes=hf.setCellContents(cell(0,1),7);
eq(hf.getCellValue(cell(2)),9);eq(hf.getCellValue(cell(2,2)),13);eq(hf.getCellValue(cell(4)).type,'NA');
assert.ok(changes.some(c=>c.address?.col===2&&c.address?.row===0&&c.newValue===9));assertions++;
hf.setCellContents(cell(1,1),1);
eq(hf.getCellValue(cell(3)),9);eq(hf.getCellValue(cell(5)),9);
hf.setCellContents(cell(4),'=MATCH(9,C1:C2,0)');eq(hf.getCellValue(cell(4)),1);
hf.undo();eq(hf.getCellValue(cell(4)).type,'NA');hf.redo();eq(hf.getCellValue(cell(4)),1);
hf.destroy();
const sheets=HyperFormula.buildFromSheets({Input:[[3]],Calc:[['=Input!A1*2']]},opts);
eq(sheets.getCellValue(cell(0,0,1)),6);sheets.setCellContents(cell(0),4);eq(sheets.getCellValue(cell(0,0,1)),8);sheets.destroy();
console.log(`BASELINE_OK assertions=${assertions} default-cycle range criterion lookup edits cross-sheet`);
