// Runnable paste-planning example.
//
//   node examples/paste-planning.mjs
//
// It exercises the three headline behaviours of Node.planPaste:
//   1. an open callout shell that needs an auto-generated title,
//   2. an open list fragment joined onto the host list,
//   3. the boundary map used to place the cursor back inside the paste.
import {Schema, Slice, Fragment} from "../src/index.js"

const schema = new Schema({
  nodes: {
    doc: {content: "block+"},
    paragraph: {content: "text*", group: "block"},
    callout: {content: "title paragraph+", group: "block"},
    title: {content: "text*"},
    list: {content: "item+", group: "block"},
    item: {content: "paragraph+"},
    text: {}
  },
  marks: {}
})
const N = schema.nodes
const p = s => N.paragraph.create(null, s ? schema.text(s) : null)
const co = (...x) => N.callout.create(null, x)
const li = (...x) => N.item.create(null, x)
const list = (...x) => N.list.create(null, x)

function show(title, result, originalSlice) {
  console.log("== " + title)
  console.log("doc:    " + result.doc.toString())
  console.log("repairs:", JSON.stringify(result.repairs))
  // `right` is where a forward (downstream) cursor goes, `left` a
  // backward (upstream) cursor; both are absolute document positions.
  console.log("first/last source boundary ->",
    JSON.stringify(result.map[0]), "...", JSON.stringify(result.map[originalSlice.content.size]))
  // prove the result can be replayed with a plain Node.replace
  const again = resultReplay(result)
  console.log("replay via Node.replace reproduces it:", again)
  console.log("")
}

let currentDoc
let currentReplacement
function resultReplay(result) {
  return currentDoc
    .replace(currentReplacement.from, currentReplacement.to, currentReplacement.slice)
    .eq(result.doc)
}

// 1. open callout (openStart = openEnd = 1) pasted at the top level.
//    The planner inserts an empty default title and closes the callout,
//    never dropping the shell or moving 乙 into the generated title.
{
  currentDoc = N.doc.create(null, [p("甲丙")])
  const slice = new Slice(Fragment.from(co(p("乙"))), 1, 1)
  const result = currentDoc.planPaste(0, 0, slice)
  currentReplacement = result.replacement
  show("open callout gets a default title", result, slice)
}

// 2. open list fragment joined onto the host's list. The closed middle
//    items survive and the result is one continuous list.
{
  currentDoc = N.doc.create(null, [list(li(p("A")))])
  const slice = new Slice(Fragment.from(list(li(p("X")), li(p("Y")), li(p("Z")))), 1, 1)
  const result = currentDoc.planPaste(6, 6, slice)
  currentReplacement = result.replacement
  show("open list joins, closed middle items kept", result, slice)
}

// 3. text paste: the map gives the exact forward/backward cursor spots.
{
  currentDoc = N.doc.create(null, [p("甲丙")])
  const slice = new Slice(Fragment.from(schema.text("乙")), 0, 0)
  const result = currentDoc.planPaste(2, 2, slice)
  currentReplacement = result.replacement
  show("bidirectional cursor mapping for an inline paste", result, slice)
  const [backward, forward] = [result.map[0].left, result.map[1].right]
  console.log("place backward cursor at", backward, "and forward cursor at", forward)
}
