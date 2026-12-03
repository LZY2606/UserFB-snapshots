// The current editor rebuilds every row and exposes only the top-level detail.
export function renderRows(i18n, rows) {
  return rows.map(({id,key,options}) => ({id,text:i18n.t(key,options),details:i18n.t(key,{...options,returnDetails:true,nest:false})}));
}
export function editResource(i18n, rows, edit) {
  i18n.addResource(edit.lng, edit.ns, edit.key, edit.value);
  return renderRows(i18n, rows);
}
