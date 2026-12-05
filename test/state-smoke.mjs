// Node-side spot checks for the JS state serialization shape shared with Go.
import * as core from '../web/core.js';
import * as S from '../web/session.js';

const rules = [
  { id: 'ab', source: 'ab', cells: '⠁', priority: 1 },
  { id: 'x', source: 'x', cells: '⠁', priority: 1 },
];
const doc = core.createDocument({ rules, text: 'ab', choices: [] });
const saved = { ...doc, id: 'demo' };
const reopened = core.normalizeDocument(JSON.parse(JSON.stringify(saved)));
if (reopened.text !== 'ab' || reopened.choices.length !== 0) throw new Error('round trip failed');
const withChoice = S.createSession({ rules, text: 'x', choices: [{ cells: '⠁', source: 'x', candidates: ['ab', 'x'], decidedAt: '2026-12-06T00:00:00Z' }] });
const copy = JSON.parse(JSON.stringify({ schema: 1, rules, text: withChoice.doc.text, choices: withChoice.doc.choices }));
const back = S.createSession(copy);
if (back.doc.choices[0].source !== 'x') throw new Error('choice round trip failed');
console.log('STATE_SMOKE_OK');
