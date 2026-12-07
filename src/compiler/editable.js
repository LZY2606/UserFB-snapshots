// Compile-time support for `editableStyles`.
//
// The origin tracker walks the parsed tag stream of one dialogue while the
// normal compiler does its own projection. It only records the dependency
// operations needed to recompute fs / PrimaryColour / alpha after style
// changes; the shared projection in ../style-edit.js turns those operations
// into the effective tag values.

function relativeFontFactor(delta) {
  // Keep in sync with the fs rule in ./tag.js: \fs+2 -> x1.2, \fs-2 -> x0.8.
  return delta > -10 ? 1 + delta / 10 : 1;
}

export function assertEditableSupported(tree) {
  for (const dialogue of tree.events.dialogue) {
    for (const segment of dialogue.Text.parsed) {
      for (const tag of segment.tags) {
        if (tag.t !== undefined) {
          throw new Error('compile: editableStyles does not support \\t animation tags');
        }
      }
    }
  }
}

export function createMarginOrigin(dialogue, margin) {
  return {
    left: { raw: dialogue.MarginL || 0, last: margin.left },
    right: { raw: dialogue.MarginR || 0, last: margin.right },
    vertical: { raw: dialogue.MarginV || 0, last: margin.vertical },
  };
}

// Per-dialogue tracker. Its cursor state mirrors the order in which tags
// apply inside and across slices; a reset (`\r`, `\rName`, unknown name)
// re-roots the cursors at the new slice's base style.
export class OriginTracker {
  constructor(styles, baseStyle) {
    this.styles = styles;
    this.baseStyle = baseStyle;
    this.sliceStyle = baseStyle;
    this.fontSize = styles[baseStyle].tag.fs;
    this.colourSource = { kind: 'style' };
    this.alphaSource = { kind: 'style' };
    this.fsOps = [];
    this.c1Ops = [];
    this.a1Ops = [];
  }

  beginSegment() {
    this.fsOps = [];
    this.c1Ops = [];
    this.a1Ops = [];
  }

  observe(tag) {
    if (tag.r !== undefined) {
      const target = this.styles[tag.r] ? tag.r : this.baseStyle;
      this.sliceStyle = target;
      this.fontSize = this.styles[target].tag.fs;
      this.colourSource = { kind: 'style' };
      this.alphaSource = { kind: 'style' };
      // A reset wipes the property tags earlier in the same brace.
      this.fsOps = [];
      this.c1Ops = [];
      this.a1Ops = [];
      return;
    }

    if (tag.fs !== undefined) {
      const raw = String(tag.fs);
      if (/^[+-]/.test(raw)) {
        const delta = Number(raw);
        this.fsOps.push({ t: 'rel', d: delta });
        this.fontSize = relativeFontFactor(delta) * this.fontSize;
      } else {
        const value = Number(raw);
        this.fsOps.push({ t: 'abs', v: value });
        this.fontSize = value;
      }
    }

    if (tag.c1 !== undefined) {
      if (tag.c1 === '') {
        // `\c` / `\1c` without a colour: clear the RGB override.
        this.c1Ops.push({ t: 'reset' });
        this.colourSource = { kind: 'style' };
      } else {
        const value = String(tag.c1);
        this.c1Ops.push({ t: 'abs', v: value });
        this.colourSource = { kind: 'abs', v: value };
      }
    }

    if (tag.a1 !== undefined) {
      const value = String(tag.a1);
      this.a1Ops.push({ t: 'abs', v: value });
      this.alphaSource = { kind: 'abs', v: value };
    }

    if (tag.alpha !== undefined) {
      // `\alpha&H..` sets all four alpha channels; track the primary one.
      const value = `00${String(tag.alpha)}`.slice(-2);
      this.a1Ops.push({ t: 'abs', v: value });
      this.alphaSource = { kind: 'abs', v: value };
    }
  }

  finishSegment() {
    const styleTag = this.styles[this.sliceStyle].tag;
    const c1 = this.colourSource.kind === 'abs' ? this.colourSource.v : styleTag.c1;
    const a1 = this.alphaSource.kind === 'abs' ? this.alphaSource.v : styleTag.a1;
    return {
      v: 1,
      fs: this.fsOps,
      c1: this.c1Ops,
      a1: this.a1Ops,
      last: { fs: this.fontSize, c1, a1 },
    };
  }
}
