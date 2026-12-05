// Target regression suite for Node.planPaste.
// Run with: node --loader ./task_support/loader.mjs task_support/run.mjs target
export async function run({model, check}) {
  const {Schema, Slice, Fragment, ReplaceError} = model

  // -------------------------------------------------------------- schemas
  const schema = new Schema({nodes: {
    doc: {content: "block+"},
    paragraph: {content: "text*", group: "block"},
    callout: {content: "title paragraph+", group: "block"},
    title: {content: "text*"},
    list: {content: "item+", group: "block"},
    item: {content: "paragraph+"},
    box: {content: "paragraph+", group: "block", isolating: true},
    atom: {group: "block", atom: true},
    inlineAtom: {inline: true, atom: true},
    text: {}
  }, marks: {strong: {}}})
  const N = schema.nodes
  const t = s => schema.text(s)
  const p = s => N.paragraph.create(null, s ? t(s) : null)
  const co = (...x) => N.callout.create(null, x)
  const li = (...x) => N.item.create(null, x)
  const list = (...x) => N.list.create(null, x)
  const box = (...x) => N.box.create(null, x)

  // Replay every ready result through the existing strict Node.replace
  // and confirm it reproduces the planned document and passes check().
  function replayable(doc, r) {
    const again = doc.replace(r.replacement.from, r.replacement.to, r.replacement.slice)
    r.doc.check()
    return again.eq(r.doc)
  }

  // 1. callout open shell: an empty title is generated, 乙 stays in paragraph
  {
    const doc = N.doc.create(null, [p("甲丙")])
    const sl = new Slice(Fragment.from(co(p("乙"))), 1, 1)
    const r = doc.planPaste(0, 0, sl)
    check(r.status, "ready", "callout paste is ready")
    check(r.doc.toJSON(), {
      type: "doc",
      content: [
        {type: "callout", content: [
          {type: "title"},
          {type: "paragraph", content: [{type: "text", text: "乙"}]}]},
        {type: "paragraph", content: [{type: "text", text: "甲丙"}]}]
    }, "callout shell kept, empty title filled, 乙 not moved into title")
    check(r.repairs, [{kind: "fill", at: 1, type: "title"}], "title fill repair with result position")
    check(replayable(doc, r), true, "callout result replays via Node.replace")
  }

  // 2. bidirectional cursor mapping for a plain text paste
  {
    const doc = N.doc.create(null, [p("甲丙")])
    const sl = new Slice(Fragment.from(t("乙")), 0, 0)
    const r = doc.planPaste(2, 2, sl)
    check(r.doc.textContent, "甲乙丙", "text paste content")
    check(r.map, [{left: 2, right: 2}, {left: 3, right: 3}],
      "backward cursor uses left, forward cursor uses right")
    check(replayable(doc, r), true, "text paste replays")
  }

  // 3. block pasted into a paragraph middle splits it, keeping both sides
  {
    const doc = N.doc.create(null, [p("甲丙")])
    const sl = new Slice(Fragment.from(co(p("乙"))), 1, 1)
    const r = doc.planPaste(2, 2, sl)
    check(r.doc.textContent, "甲乙丙", "split keeps left and right host text")
    check(r.repairs.some(x => x.kind === "split"), true, "a split repair is recorded")
    check(r.repairs.some(x => x.kind === "fill" && x.type === "title"), true,
      "the open shell is still completed after splitting")
    check(replayable(doc, r), true, "split result replays")
  }

  // 4. open list join keeps every closed middle list item in one list
  {
    const doc = N.doc.create(null, [list(li(p("A")))])
    const sl = new Slice(Fragment.from(list(li(p("X")), li(p("Y")), li(p("Z")))), 1, 1)
    const r = doc.planPaste(6, 6, sl)
    check(r.doc.firstChild.type.name, "list", "open list joins into a single list")
    check(r.doc.firstChild.childCount, 4, "closed middle items are retained, not reordered")
    check(r.doc.textContent, "AXYZ", "joined list item order preserved")
    check(r.repairs.filter(x => x.kind === "join").map(x => x.type), ["list"],
      "join repair names the shell type that merged into its host")
    check(replayable(doc, r), true, "joined list replays")
  }

  // 5. every integer source boundary maps inside the inserted region, in order
  {
    const doc = N.doc.create(null, [list(li(p("A")))])
    const sl = new Slice(Fragment.from(list(li(p("X")), li(p("Y")))), 1, 1)
    const r = doc.planPaste(6, 6, sl)
    check(r.map.length, sl.content.size + 1, "one map entry per slice.content boundary")
    let monotonic = true, inside = true
    for (let i = 0; i < r.map.length; i++) {
      if (r.map[i].left > r.map[i].right) inside = false
      if (r.map[i].left < r.inserted.from || r.map[i].right > r.inserted.to) inside = false
      if (i && r.map[i].left < r.map[i - 1].left) monotonic = false
    }
    check(monotonic, true, "source boundaries keep their order in the result")
    check(inside, true, "every mapped boundary lies within the inserted region")
  }

  // 6. asymmetric open depths (openStart 1, openEnd 0)
  {
    const doc = N.doc.create(null, [list(li(p("A")))])
    const sl = new Slice(Fragment.from(list(li(p("B")))), 1, 0)
    const r = doc.planPaste(6, 6, sl)
    check(r.status, "ready", "asymmetric open slice is placeable")
    check(r.doc.textContent, "AB", "asymmetric slice content preserved")
    check(replayable(doc, r), true, "asymmetric result replays")
  }

  // 7. shell attribute mismatch: shell is retained, never joined onto host
  const attrSchema = new Schema({nodes: {
    doc: {content: "block+"},
    paragraph: {content: "text*", group: "block"},
    callout: {attrs: {level: {default: 0}}, content: "paragraph+", group: "block"},
    text: {}
  }, marks: {}})
  {
    const A = attrSchema.nodes
    const doc = A.doc.create(null, [A.callout.create({level: 1}, [A.paragraph.create(null, attrSchema.text("H"))])])
    const shell = A.callout.create({level: 2}, [A.paragraph.create(null, attrSchema.text("X"))])
    const sl = new Slice(Fragment.from(shell), 1, 1)
    const r = doc.planPaste(5, 5, sl)
    let levels = []
    r.doc.descendants(n => { if (n.type.name === "callout") levels.push(n.attrs.level) })
    check(levels, [1, 2], "mismatched shell keeps its own attrs instead of joining")
    check(replayable(doc, r), true, "attr-mismatch result replays")
  }

  // 8. shared wrapping beats per-item wrapping (fewer new nodes)
  const wrapSchema = new Schema({nodes: {
    doc: {content: "section+"},
    section: {content: "block+", group: "block"},
    paragraph: {content: "text*", group: "block"},
    text: {}
  }, marks: {}})
  {
    const W = wrapSchema.nodes
    const doc = W.doc.create(null, [W.section.create(null, [W.paragraph.create(null, wrapSchema.text("H"))])])
    const sl = new Slice(Fragment.from([W.paragraph.create(null, wrapSchema.text("Q")),
                                        W.paragraph.create(null, wrapSchema.text("R"))]), 0, 0)
    const r = doc.planPaste(0, 0, sl)
    check(r.doc.childCount, 2, "one new section wraps both contiguous paragraphs")
    check(r.doc.child(0).childCount, 2, "the two paragraphs share a single wrapper")
    check(r.repairs.filter(x => x.kind === "wrap").length, 1, "exactly one wrap node is added")
    check(replayable(doc, r), true, "shared-wrap result replays")
  }

  // 9. when a wrapper can hold only one child, nodes are wrapped individually
  const oneSchema = new Schema({nodes: {
    doc: {content: "section+"},
    section: {content: "paragraph"},
    paragraph: {content: "text*", group: "block"},
    text: {}
  }, marks: {}})
  {
    const O = oneSchema.nodes
    const doc = O.doc.create(null, [O.section.create(null, [O.paragraph.create(null, oneSchema.text("H"))])])
    const sl = new Slice(Fragment.from([O.paragraph.create(null, oneSchema.text("Q")),
                                        O.paragraph.create(null, oneSchema.text("R"))]), 0, 0)
    const r = doc.planPaste(0, 0, sl)
    check(r.doc.childCount, 3, "each paragraph gets its own single-child section")
    check(r.repairs.filter(x => x.kind === "wrap").length, 2, "two wrap nodes for two paragraphs")
    check(replayable(doc, r), true, "per-item wrap result replays")
  }

  // 10. a required, default-less attribute blocks an otherwise needed wrapper
  const reqSchema = new Schema({nodes: {
    doc: {content: "block*"},
    paragraph: {content: "text*", group: "block"},
    need: {attrs: {id: {}}, content: "special+"},
    widget: {group: "special"},
    text: {}
  }, marks: {}})
  {
    const R = reqSchema.nodes
    const doc = R.doc.createAndFill()
    const before = JSON.stringify(doc.toJSON())
    const sl = new Slice(Fragment.from(R.widget.create()), 0, 0)
    const r = doc.planPaste(0, 0, sl)
    check(r.status, "unplaceable", "no fabricated id attribute -> unplaceable")
    check(JSON.stringify(doc.toJSON()), before, "unplaceable leaves the document unchanged")
  }

  // 11. isolating boundary: a block split stays inside the isolating node
  {
    const doc = N.doc.create(null, [box(p("甲丙"))])
    const sl = new Slice(Fragment.from(p("乙")), 0, 0)
    const r = doc.planPaste(3, 3, sl)
    check(r.doc.firstChild.type.name, "box", "paste does not cross the isolating boundary")
    check(r.doc.textContent, "甲乙丙", "splitting happens inside the isolating box")
    check(replayable(doc, r), true, "isolating result replays")

    // a block the box cannot contain must not escape across the boundary
    const escape = doc.planPaste(3, 3, new Slice(Fragment.from(co(p("乙"))), 0, 0))
    check(escape.status, "unplaceable", "non-fitting block cannot cross an isolating ancestor")
  }

  // 12. marks and atom leaves are preserved verbatim
  {
    const strong = schema.marks.strong.create()
    const doc = N.doc.create(null, [p("甲丙")])
    const sl = new Slice(Fragment.from([schema.text("乙", [strong]), N.atom.create()]), 0, 0)
    const r = doc.planPaste(0, 0, sl)
    let markKept = false, atomKept = false
    r.doc.descendants(n => {
      if (n.isText && n.text === "乙" && strong.isInSet(n.marks)) markKept = true
      if (n.type.name === "atom") atomKept = true
    })
    check(markKept, true, "strong mark survives planning")
    check(atomKept, true, "atom leaf survives planning")
    check(replayable(doc, r), true, "marks/atom result replays")
  }

  // 13. inline atom boundaries all map correctly and stay ordered
  {
    const inlineSchema = new Schema({nodes: {
      doc: {content: "block+"},
      paragraph: {content: "(text | inlineAtom)*", group: "block"},
      inlineAtom: {inline: true, atom: true},
      text: {}
    }, marks: {}})
    const I = inlineSchema.nodes
    const doc = I.doc.create(null, [I.paragraph.create(null, inlineSchema.text("HH"))])
    const sl = new Slice(Fragment.from([inlineSchema.text("ab"), I.inlineAtom.create(), inlineSchema.text("c")]), 0, 0)
    const r = doc.planPaste(1, 1, sl)
    check(r.map.length, sl.content.size + 1, "all inline boundaries are represented")
    check(r.map.every((m, i) => i === 0 || m.left >= r.map[i - 1].left), true,
      "inline atom interior boundaries keep source order")
    check(replayable(doc, r), true, "inline atom result replays")
  }

  // 14. recursive content expression terminates and still places the slice
  const recSchema = new Schema({nodes: {
    doc: {content: "block+"},
    section: {content: "block+", group: "block"},
    paragraph: {content: "text*", group: "block"},
    text: {}
  }, marks: {}})
  {
    const Rc = recSchema.nodes
    const p2 = s => Rc.paragraph.create(null, s ? recSchema.text(s) : null)
    const sec = (...x) => Rc.section.create(null, x)
    const doc = Rc.doc.create(null, [p2("H")])
    const sl = new Slice(Fragment.from(sec(sec(p2("X")))), 2, 2)
    const r = doc.planPaste(0, 0, sl)
    check(r.status, "ready", "recursive schema planning terminates and succeeds")
    check(replayable(doc, r), true, "recursive-schema result replays")
  }

  // 15. among fill paths the lowest-node-cost completion is chosen
  const costSchema = new Schema({nodes: {
    doc: {content: "block+"},
    paragraph: {content: "text*", group: "block"},
    box: {content: "(head | short) paragraph+", group: "block"},
    head: {content: "paragraph"},
    short: {content: "paragraph"},
    text: {}
  }, marks: {}})
  {
    const C = costSchema.nodes
    const p2 = s => C.paragraph.create(null, s ? costSchema.text(s) : null)
    const doc = C.doc.create(null, [p2("H")])
    const sl = new Slice(Fragment.from(C.box.create(null, [p2("X")])), 1, 1)
    const r = doc.planPaste(0, 0, sl)
    check(r.repairs[0].kind, "fill", "the cheaper fill-before path is selected")
    check(r.repairs.map(x => x.type).includes("head") || r.repairs.map(x => x.type).includes("short"),
      true, "a generatable default node fills the required first child")
    check(replayable(doc, r), true, "fill-cost result replays")
  }

  // 16. ordinary fully-fitting replacement matches Node.replace exactly
  {
    const doc = N.doc.create(null, [p("甲丙")])
    const sl = new Slice(Fragment.from(t("乙")), 0, 0)
    const strict = doc.replace(2, 2, sl)
    const r = doc.planPaste(2, 2, sl)
    check(r.doc.eq(strict), true, "planPaste equals Node.replace for a normal fit")
  }

  // 17. strict Node.replace still rejects what it always did
  {
    const doc = N.doc.create(null, [p("甲丙")])
    const sl = new Slice(Fragment.from(co(p("乙"))), 1, 1)
    let threw = false
    try { doc.replace(0, 0, sl) } catch (e) { threw = e instanceof ReplaceError }
    check(threw, true, "Node.replace keeps its strict failure behavior")
    check(doc.planPaste(0, 0, sl).status, "ready", "planPaste repairs the same slice")
  }

  // 18. inputs are never mutated
  {
    const doc = N.doc.create(null, [p("甲丙")])
    const before = JSON.stringify(doc.toJSON())
    const sl = new Slice(Fragment.from(co(p("乙"))), 1, 1)
    const sliceBefore = JSON.stringify(sl.toJSON())
    doc.planPaste(0, 0, sl)
    check(JSON.stringify(doc.toJSON()), before, "the original document is untouched")
    check(JSON.stringify(sl.toJSON()), sliceBefore, "the original slice is untouched")
  }

  // 19. closed nodes inside an open shell stay whole (shell not stripped)
  {
    const closedSchema = new Schema({nodes: {
      doc: {content: "block+"},
      paragraph: {content: "text*", group: "block"},
      list: {content: "item+", group: "block"},
      item: {content: "(paragraph | callout)+"},
      callout: {content: "paragraph+", group: "block"},
      text: {}
    }, marks: {}})
    const K = closedSchema.nodes
    const p2 = s => K.paragraph.create(null, s ? closedSchema.text(s) : null)
    const doc = K.doc.create(null, [K.list.create(null, [K.item.create(null, [p2("A")])])])
    const sl = new Slice(Fragment.from(K.list.create(null, [K.item.create(null,
      [p2("X"), K.callout.create(null, [p2("KEEP")]), p2("Z")])])), 1, 1)
    const r = doc.planPaste(6, 6, sl)
    let kept = false
    r.doc.descendants(n => { if (n.type.name === "callout" && n.textContent === "KEEP") kept = true })
    check(kept, true, "a closed callout inside the open list is preserved whole")
    check(replayable(doc, r), true, "closed-node result replays")
  }
}
