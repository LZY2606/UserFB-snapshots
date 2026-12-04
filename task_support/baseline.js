export async function run({DesignToken,DOM,FASTElement,check}) {
 const left=document.createElement('div'),right=document.createElement('div');
 const child=document.createElement('div');document.body.append(left,right);left.append(child);
 const base=DesignToken.create('panel-base').withDefault(2);
 const doubled=DesignToken.create('panel-double').withDefault(el=>base.getValueFor(el)*2);
 base.setValueFor(left,10);base.setValueFor(right,20);
 check(base.getValueFor(child)===10,'ordinary inheritance');
 check(doubled.getValueFor(child)===20,'derived token');
 base.setValueFor(child,7);check(doubled.getValueFor(child)===14,'local derived override');
 base.deleteValueFor(child);check(doubled.getValueFor(child)===20,'delete restores inherited value');
 DesignToken.notifyDisconnection(child);right.append(child);DesignToken.notifyConnection(child);
 check(base.getValueFor(child)===20&&doubled.getValueFor(child)===40,'ordinary DOM reparent');
 base.setValueFor(right,25);check(doubled.getValueFor(child)===50,'live derived dependency');
 DOM.processUpdates();
 check(String(right.style.getPropertyValue('--panel-double')).trim()==='50','CSS reflection on physical provider');
 class Host extends FASTElement {}
 FASTElement.define(Host,{name:'theme-baseline-host'});
 const host=document.createElement('theme-baseline-host');document.body.append(host);base.setValueFor(host,3);
 check(doubled.getValueFor(host)===6,'FASTElement production token path');DOM.processUpdates();
 check(host.shadowRoot!==null,'FASTElement shadow host');
 const sheet=host.shadowRoot.querySelector('style')?.sheet;
 check(sheet&&Array.from(sheet.cssRules).some(r=>String(r.style.getPropertyValue('--panel-double'))==='6'),'FASTElement CSS target');host.remove();
 console.log('LOGICAL_PARENT_API='+typeof DesignToken.setThemeParent);
 console.log('BASELINE values=10/20/14/20/40/50 css=50');
 left.remove();right.remove();
}
