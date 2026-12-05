// Built-in textbook samples. All cells are fabricated for the course; this is
// not standard braille.
export const samples = {
  'lesson-basic': {
    name: '第 1 课：双字母缩写与整词规则',
    text: 'ab abc ab',
    rules: [
      { id: 'ab-whole', source: 'ab', cells: '⠁⠃', priority: 5, wholeWord: true },
      { id: 'ab-any', source: 'ab', cells: '⠁', priority: 2, wholeWord: false },
      { id: 'c-any', source: 'c', cells: '⠉', priority: 1, wholeWord: false },
      { id: 'a-any', source: 'a', cells: '⠁', priority: 1, wholeWord: false },
      { id: 'b-any', source: 'b', cells: '⠃', priority: 1, wholeWord: false },
      { id: 'space', source: ' ', cells: '⠀', priority: 0, wholeWord: false },
    ],
    choices: [],
  },
  'lesson-ambiguous': {
    name: '同一 cells 对应两个 source',
    text: 'ab x',
    rules: [
      { id: 'ab-any', source: 'ab', cells: '⠁', priority: 2, wholeWord: false },
      { id: 'x-any', source: 'x', cells: '⠁', priority: 2, wholeWord: false },
      { id: 'space', source: ' ', cells: '⠀', priority: 0, wholeWord: false },
    ],
    choices: [],
  },
  'lesson-whole-word': {
    name: '整词规则在词边界失效',
    text: 'ab',
    rules: [
      { id: 'ab-whole', source: 'ab', cells: '⠁⠃', priority: 5, wholeWord: true },
      { id: 'ab-any', source: 'ab', cells: '⠁', priority: 2, wholeWord: false },
      { id: 'a-any', source: 'a', cells: '⠁', priority: 1, wholeWord: false },
      { id: 'b-any', source: 'b', cells: '⠃', priority: 1, wholeWord: false },
    ],
    choices: [],
  },
};

export function sampleNames() { return Object.keys(samples); }
