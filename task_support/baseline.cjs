'use strict';
module.exports=async function({Wizard,fixture,check}){
 fixture.install();const f=fixture.create();const w=new Wizard({highlight:false});w.init();
 check(w.getCurrentStep()===0,'initial step');
 check(w.checkForm().error===true,'required empty');
 await f.click(f.button('next'));
 check(w.getCurrentStep()===0,'invalid forward blocked');
 f.fields.first.value='Ada';await f.click(f.button('next'));
 check(w.getCurrentStep()===1,'valid button forward');
 await f.click(f.button('prev'));check(w.getCurrentStep()===0,'back ignores empty second');
 f.fields.second.value='Lab';await f.click(f.button('next'));await f.click(f.button('next'));
 check(w.getCurrentStep()===2&&w.last_step===2,'linear completion');
 let submits=0;f.root.addEventListener('wz.form.submit',()=>submits++);
 await f.click(f.button('finish'));check(submits===1,'native finish event');
 console.log('BASELINE real Wizard init required next prev finish 0 1 0 2');
 check(w.setStep(999)===2&&w.setStep(-1)===0,'production clamp');
 check(typeof w.getBranchState==='undefined'&&typeof w.exportBranchDraft==='undefined','branch API gap');
 console.log('GAP numeric last_step=2; branch path and completion receipts absent');
};
