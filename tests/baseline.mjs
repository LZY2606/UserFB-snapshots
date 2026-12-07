export async function run(check) {
 const element=document.createElement('span');document.getElementById('fixture').append(element);
 const api=window.MathQuill.getInterface(3).MathField(element);
 api.latex('x+\\frac{ab}{cd}+y');
 check(api.latex()==='x+\\frac{ab}{cd}+y','parse and serialize fraction');
 const ctrl=api.__controller, root=ctrl.root;
 let frac=root.getEnd(-1);while(frac && frac.ctrlSeq!=='\\frac')frac=frac[1];
 check(!!frac,'production fraction node');
 const numerator=frac.getEnd(-1),denominator=frac.getEnd(1);
 check(numerator.latex()==='ab' && denominator.latex()==='cd','independent child blocks');
 api.moveToRightEnd().typedText('z');
 check(api.latex()==='x+\\frac{ab}{cd}+yz','ordinary production typing');
 api.latex('x+\\frac{ab}{cd}+y');
 frac=ctrl.root.getEnd(-1);while(frac && frac.ctrlSeq!=='\\frac')frac=frac[1];
 const cursor=ctrl.cursor;
 cursor.insAtRightEnd(frac.getEnd(-1));cursor.startSelection();
 cursor.insAtLeftEnd(frac.getEnd(1));cursor.select();
 check(cursor.selection.getEnd(-1)===frac && cursor.selection.getEnd(1)===frac,'cross-block range is promoted to whole fraction');
 check(element.querySelectorAll('.mq-selection').length===1,'real selection wrapper created');
 api.typedText('z');
 check(api.latex()==='x+z+y','upstream cross-block replacement removes entire fraction');
 check(typeof api.selectBranchRange==='undefined','new branch-range API absent');
 api.revert();
 check(!element.querySelector('.mq-root-block'),'revert releases field DOM');
}
