import { compileText } from './text.js';
import { createMarginOrigin } from './editable.js';

export function compileDialogues({ styles, dialogues, editable = false }) {
  let minLayer = Infinity;
  const results = [];
  for (let i = 0; i < dialogues.length; i++) {
    const dia = dialogues[i];
    if (dia.Start >= dia.End) {
      continue;
    }
    if (!styles[dia.Style]) {
      dia.Style = 'Default';
    }
    const stl = styles[dia.Style].style;
    const compiledText = compileText({
      styles,
      style: dia.Style,
      parsed: dia.Text.parsed,
      start: dia.Start,
      end: dia.End,
      editable,
    });
    const alignment = compiledText.alignment || stl.Alignment;
    minLayer = Math.min(minLayer, dia.Layer);
    const margin = {
      left: dia.MarginL || stl.MarginL,
      right: dia.MarginR || stl.MarginR,
      vertical: dia.MarginV || stl.MarginV,
    };
    const result = {
      layer: dia.Layer,
      start: dia.Start,
      end: dia.End,
      style: dia.Style,
      name: dia.Name,
      // reset style by `\r` will not effect margin and alignment
      margin,
      effect: dia.Effect,
    };
    if (editable) {
      result.marginOrigin = createMarginOrigin(dia, margin);
    }
    results.push(Object.assign(result, compiledText, { alignment }));
  }
  for (let i = 0; i < results.length; i++) {
    results[i].layer -= minLayer;
  }
  return results.sort((a, b) => a.start - b.start || a.end - b.end);
}
