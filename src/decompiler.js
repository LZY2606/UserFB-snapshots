import { stringifyInfo, stringifyTime, stringifyEffect } from './stringifier.js';
import { stylesFormat, eventsFormat } from './utils.js';
import {
  isEditableDocument,
  serializeOriginTags,
  editableMarginValues,
} from './style-edit.js';

export function decompileStyle({ style, tag }) {
  const obj = Object.assign({}, style, {
    PrimaryColour: `&H${tag.a1}${tag.c1}`,
    SecondaryColour: `&H${tag.a2}${tag.c2}`,
    OutlineColour: `&H${tag.a3}${tag.c3}`,
    BackColour: `&H${tag.a4}${tag.c4}`,
  });
  return `Style: ${stylesFormat.map((fmt) => obj[fmt]).join()}`;
}

const drawingInstructionMap = {
  M: 'm',
  L: 'l',
  C: 'b',
};

export function decompileDrawing({ instructions }) {
  return instructions.map(({ type, points }) => (
    [drawingInstructionMap[type]]
      .concat(...points.map(({ x, y }) => [x, y]))
      .join(' ')
  )).join(' ');
}

const ca = (x) => (n) => (_) => `${n}${x}&H${_}&`;
const c = ca('c');
const a = ca('a');

const tagDecompiler = {
  c1: c(1),
  c2: c(2),
  c3: c(3),
  c4: c(4),
  a1: a(1),
  a2: a(2),
  a3: a(3),
  a4: a(4),
  pos: (_) => `pos(${[_.x, _.y]})`,
  org: (_) => `org(${[_.x, _.y]})`,
  move: (_) => `move(${[_.x1, _.y1, _.x2, _.y2, _.t1, _.t2]})`,
  fade: (_) => (
    _.type === 'fad'
      ? `fad(${[_.t1, _.t2]})`
      : `fade(${[_.a1, _.a2, _.a3, _.t1, _.t2, _.t3, _.t4]})`
  ),
  clip: (_) => `${_.inverse ? 'i' : ''}clip(${
    _.dots
      ? `${[_.dots.x1, _.dots.y1, _.dots.x2, _.dots.y2]}`
      : `${_.scale === 1 ? '' : `${_.scale},`}${decompileDrawing(_.drawing)}`
  })`,
  // eslint-disable-next-line no-use-before-define
  t: (arr) => arr.map((_) => `t(${[_.t1, _.t2, _.accel, decompileTag(_.tag)]})`).join('\\'),
};

export function decompileTag(tag) {
  return Object.keys(tag).map((key) => {
    const fn = tagDecompiler[key] || ((_) => `${key}${_}`);
    return `\\${fn(tag[key])}`;
  }).join('');
}

export function decompileSlice(slice) {
  return slice.fragments.map(({ tag, text, drawing }) => {
    const tagText = decompileTag(tag);
    return `${tagText ? `{${tagText}}` : ''}${drawing ? decompileDrawing(drawing) : text}`;
  }).join('');
}

export function decompileText(dia, style) {
  return dia.slices
    .filter((slice) => slice.fragments.length)
    .map((slice, idx) => {
      const sliceCopy = JSON.parse(JSON.stringify(slice));
      const tag = {};
      if (idx || slice.style !== dia.style) {
        tag.r = slice.style === dia.style ? '' : slice.style;
      }
      if (!idx) {
        if (style.Alignment !== dia.alignment) {
          tag.an = dia.alignment;
        }
        ['pos', 'org', 'move', 'fade', 'clip'].forEach((key) => {
          if (dia[key]) {
            tag[key] = dia[key];
          }
        });
      }
      // make sure additional tags are first
      sliceCopy.fragments[0].tag = Object.assign(tag, sliceCopy.fragments[0].tag);
      return sliceCopy;
    })
    .map(decompileSlice)
    .join('');
}

// Serialize one editable fragment. The tracked fs/c1/a1 values are written
// from the saved dependency operations (so `\fs+2`, empty `\c` resets and
// explicit alpha overrides survive instead of being flattened to numbers),
// while every other compiled tag keeps the regular serialization.
function decompileEditableFragment(fragment) {
  const inner = serializeOriginTags(fragment.origin);
  const restTag = {};
  Object.keys(fragment.tag || {}).forEach((key) => {
    if (key === 'fs' || key === 'c1' || key === 'a1') return;
    restTag[key] = fragment.tag[key];
  });
  const rest = decompileTag(restTag);
  if (rest) {
    inner.push(rest.slice(1));
  }
  return inner.join('\\');
}

export function decompileEditableText(dia, style) {
  return dia.slices
    .filter((slice) => slice.fragments.length)
    .map((slice, idx) => {
      const prefix = {};
      if (idx || slice.style !== dia.style) {
        prefix.r = slice.style === dia.style ? '' : slice.style;
      }
      if (!idx) {
        if (style.Alignment !== dia.alignment) {
          prefix.an = dia.alignment;
        }
        ['pos', 'org', 'move', 'fade', 'clip'].forEach((key) => {
          if (dia[key]) {
            prefix[key] = dia[key];
          }
        });
      }
      const prefixInner = decompileTag(prefix).replace(/^\\/, '');
      return slice.fragments.map((fragment, fragmentIdx) => {
        const fragmentInner = decompileEditableFragment(fragment);
        let tags = fragmentInner;
        if (fragmentIdx === 0 && prefixInner) {
          tags = tags ? `${prefixInner}\\${tags}` : prefixInner;
        }
        const tagText = tags ? `{\\${tags}}` : '';
        return `${tagText}${fragment.drawing ? decompileDrawing(fragment.drawing) : fragment.text}`;
      }).join('');
    })
    .join('');
}

function getMargin(margin, styleMargin) {
  return margin === styleMargin ? '0000' : margin;
}

export function decompileDialogue(dia, style, editable = false) {
  const marginFields = editable && dia.marginOrigin
    ? editableMarginValues(dia)
    : [
      getMargin(dia.margin.left, style.MarginL),
      getMargin(dia.margin.right, style.MarginR),
      getMargin(dia.margin.vertical, style.MarginV),
    ];
  const text = editable
    ? decompileEditableText(dia, style)
    : decompileText(dia, style);
  return `Dialogue: ${[
    dia.layer,
    stringifyTime(dia.start),
    stringifyTime(dia.end),
    dia.style,
    dia.name,
    ...marginFields,
    stringifyEffect(dia.effect),
    text,
  ].join()}`;
}

export function decompile(doc) {
  const editable = isEditableDocument(doc);
  const { info, width, height, collisions, styles, dialogues } = doc;
  return [
    '[Script Info]',
    stringifyInfo(Object.assign({}, info, {
      PlayResX: width,
      PlayResY: height,
      Collisions: collisions,
    })),
    '',
    '[V4+ Styles]',
    `Format: ${stylesFormat.join(', ')}`,
    ...Object.keys(styles).map((name) => decompileStyle(styles[name])),
    '',
    '[Events]',
    `Format: ${eventsFormat.join(', ')}`,
    // Sort a copy so decompiling never reorders the caller's document array.
    ...[...dialogues]
      .sort((x, y) => x.start - y.start || x.end - y.end)
      .map((dia) => decompileDialogue(dia, styles[dia.style].style, editable)),
    '',
  ].join('\n');
}
