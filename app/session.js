import i18next from '../src/i18next.js';
export async function createAppInstance() {
  const i18n = i18next.createInstance();
  await i18n.init({initAsync:false,lng:'de-CH',fallbackLng:'en',ns:['catalog','common'],defaultNS:'catalog',fallbackNS:'common',keySeparator:false,
    resources:{'de-CH':{catalog:{}},en:{catalog:{summary:'Basket: $t(item, {"count": {{n}}})',item_one:'{{count}} item',item_other:'{{count}} items',total:'Total',other:'Independent'},common:{help:'Help'}}}});
  return i18n;
}
export const rows = [{id:'basket',key:'summary',options:{n:2}},{id:'help',key:'help',options:{}},{id:'other',key:'other',options:{}}];
