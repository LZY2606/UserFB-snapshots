import assert from 'node:assert/strict';
import {existsSync} from 'node:fs';
import {browser} from './browser.mjs';
const b=await browser();
try{
  await b.open(new URL('../www/index.html',import.meta.url).href);
  const actual=await b.evaluate(`(async()=>{
    const {State,makeToml,reflowInheritedColors,importToml,UZIP}=ThemeBaseline;
    State.newProject('empty');reflowInheritedColors(true);
    const old=State.theme.colors.primary,oldSurface=State.theme.colors.surfaceTint;
    State.execute('change primary',()=>{State.theme.colors.primary='#123456';reflowInheritedColors(true)},()=>{State.theme.colors.primary=old;reflowInheritedColors(true)});
    const forward={primary:State.theme.colors.primary,surface:State.theme.colors.surfaceTint};
    State.undo();const undo=State.theme.colors.primary;State.redo();
    const text=makeToml(State.theme,{});
    const zip=UZIP.encode({'theme.txt':new TextEncoder().encode(text)});
    const imported=importToml(zip,false);
    return {old,oldSurface,forward,undo,redo:State.theme.colors.primary,roles:Object.keys(State.theme.colors).length,
      importedPrimary:imported.newTheme.colors.primary,inherited:imported.newTheme.internal.inheritedColors.surfaceTint,
      zipFiles:Object.keys(UZIP.parse(zip)),hasInternalGraph:!!State.theme.internal.tokenProject,
      tomlHasLiteral:text.includes('primary = "#123456"'),canvas:document.querySelectorAll('canvas').length,
      literalRoleNames:Object.keys(State.theme.colors).filter(k=>!/^#[a-fA-F0-9]{6}([a-fA-F0-9]{2})?$/.test(State.theme.colors[k]))};
  })()`);
  assert.equal(actual.forward.primary,'#123456');assert.equal(actual.forward.surface,'#123456');
  assert.equal(actual.undo,actual.old);assert.equal(actual.redo,'#123456');assert.equal(actual.importedPrimary,'#123456');
  assert.equal(actual.inherited,true);assert.equal(actual.tomlHasLiteral,true);assert.deepEqual(actual.zipFiles,['theme.txt']);
  assert.equal(actual.hasInternalGraph,false);assert.ok(actual.roles>40);assert.ok(actual.canvas>0);assert.deepEqual(actual.literalRoleNames,[]);
  assert.equal(existsSync(new URL('../core/token-project.ts',import.meta.url)),false);
  console.log('BASELINE_OK roles='+actual.roles+' inherited-surface=#123456 undo-redo=ok zip-import=#123456 canvas='+actual.canvas);
  console.log('CAPABILITY_GAP token-project-module=absent project-zip-member=absent existing-inheritance=builtin-only');
}finally{await b.close()}
