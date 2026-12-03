export default async function({assert,create,Backbone}){
  let prepareCalls=0;
  const model=new Backbone.Model({shipping:{country:'uk',postcode:'SW1A'},billing:{reference:'saved'}});
  const form=create({model,schema:{
    shipping:{type:'Object',subSchema:{country:{type:'Text',prepare:()=>{prepareCalls++;return 'GB';}},postcode:{type:'Text',validators:['required']}}},
    billing:{type:'Object',subSchema:{reference:{type:'Text',validators:['required']}}}
  }});
  const shipping=form.fields.shipping.editor.nestedForm;
  if(!shipping)console.error('RENDER_DIAGNOSTIC',form.el.outerHTML,form.fields.shipping.editor.constructor===Backbone.Form.editors.Object,form.$('[data-fieldsets]').length);
  assert.equal(shipping.getValue('country'),'uk','nested editor reads source value');
  shipping.setValue('postcode','');
  const invalid=form.commit();
  assert.ok(invalid?.shipping?.postcode,'nested validation failure routed');
  assert.equal(model.get('shipping').postcode,'SW1A','invalid commit leaves model');
  shipping.setValue('postcode','EC1A');
  form.fields.billing.editor.nestedForm.setValue('reference','other draft');
  let changes=0;model.on('change',()=>changes++);
  const committed=form.commit();
  assert.equal(committed,undefined,'normal sync commit result');
  assert.equal(model.get('shipping').postcode,'EC1A');
  assert.equal(model.get('billing').reference,'other draft','existing commit writes whole form');
  assert.equal(model.get('shipping').country,'uk','existing commit does not normalize');
  assert.equal(prepareCalls,0,'schema prepare unsupported by original sync commit');
  assert.equal(changes,1,'one Backbone model change');
  form.remove();
  return{nestedInvalidPreserved:'SW1A',committedPostcode:'EC1A',wholeFormBilling:'other draft',rawCountry:'uk',prepareCalls,modelChanges:changes};
}
