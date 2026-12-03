import assert from 'node:assert/strict';
import i18next from '../src/index.js';
const i=i18next.createInstance();await i.init({lng:'en',resources:{en:{translation:{hi:'Hi {{name}}',files_one:'one file',files_other:'{{count}} files'}}}});assert.equal(i.t('hi',{name:'<A>'}),'Hi &lt;A&gt;');assert.equal(i.t('files',{count:2}),'2 files');console.log('I18NEXT_SOURCE_BASELINE_OK');
if(typeof i.tParts !== 'undefined') throw Error('expected tParts capability gap');
