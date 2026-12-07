import { parse } from '../parser/index.js';
import { projectEditableDocument } from '../style-edit.js';
import { assertEditableSupported } from './editable.js';
import { compileDialogues } from './dialogues.js';
import { compileStyles } from './styles.js';

export function compile(text, options = {}) {
  const editableStyles = options.editableStyles === true;
  const tree = parse(text);
  if (editableStyles) {
    assertEditableSupported(tree);
  }
  const info = Object.assign(options.defaultInfo || {}, tree.info);
  const styles = compileStyles({
    info,
    style: tree.styles.style,
    defaultStyle: options.defaultStyle || {},
  });
  const doc = {
    info,
    width: info.PlayResX * 1 || null,
    height: info.PlayResY * 1 || null,
    wrapStyle: /^[0-3]$/.test(info.WrapStyle) ? info.WrapStyle * 1 : 2,
    collisions: info.Collisions || 'Normal',
    styles,
    dialogues: compileDialogues({
      styles,
      dialogues: tree.events.dialogue,
      editable: editableStyles,
    }),
  };
  if (editableStyles) {
    // Marker so updateStyles can tell editable documents apart from the
    // plain compiled structures produced without the option.
    doc.editableStyles = true;
    // Replace the legacy flattened projections of fs/c1/a1 with values
    // recomputed from the saved dependency origins and the current styles.
    projectEditableDocument(doc);
  }
  return doc;
}
