import { test, after } from "node:test"
import { Trix, createEditor, closeEnvironment } from "./environment.mjs"
import { verify } from "./checks.mjs"

const file = (name, size, type = "text/plain") => new File([ new Uint8Array(size) ], name, { type })

const OBJECT_REPLACEMENT_CHARACTER = "￼"

const readyAttachment = (name) =>
  new Trix.Attachment({
    filename: `${name}.txt`,
    filesize: name.length,
    contentType: "text/plain",
    url: `/${name}.txt`,
    href: `/${name}.txt`,
  })

// A production Editor/Composition pair without a DOM editor element, using a
// minimal selection manager stand-in.
function makeHeadlessEditor() {
  const composition = new Trix.Composition()
  const selection = { range: [{ index: 0, offset: 0 }, { index: 0, offset: 0 }] }
  const selectionManager = {
    getLocationRange: () => selection.range,
    setLocationRange: (range) => { selection.range = range },
  }
  composition.delegate = {
    getSelectionManager: () => selectionManager,
    compositionDidRequestChangingSelectionToLocationRange: (range) => selectionManager.setLocationRange(range),
  }
  const editor = new Trix.Editor(composition, selectionManager, null)
  return { editor, composition }
}

after(async () => {
  await closeEnvironment()
})

// 1. Real trix-editor: replacement swaps the displayed file, keeps the stable
//    ManagedAttachment wrapper and position, and emits exactly one replace
//    event without add/remove. Includes ticket validation rules.
test("replacement keeps a stable wrapper, position and DOM, with one replace event", async () => {
  const element = await createEditor()
  const editor = element.editor
  const counts = { add: 0, remove: 0, replace: 0 }
  let wrapper
  let replaceWrapper
  let replaceTicket
  let changeCount = 0
  element.addEventListener("trix-change", () => { changeCount++ })
  element.addEventListener("trix-attachment-add", (event) => { counts.add++; wrapper = event.attachment })
  element.addEventListener("trix-attachment-remove", () => counts.remove++)
  element.addEventListener("trix-attachment-replace", (event) => {
    counts.replace++
    replaceWrapper = event.attachment
    replaceTicket = event.ticket
  })

  try {
    const attachment = readyAttachment("A")
    editor.insertAttachment(attachment)
    const logicalId = attachment.id

    await verify((check) => {
      check(wrapper.id === logicalId, "wrapper id is the exposed attachment id")
      const initial = editor.getAttachmentFileState(logicalId)
      check(initial.status === "ready" && initial.version === 1, "linked attachment starts as ready v1")
      check(initial.url === "/A.txt" && initial.href === "/A.txt", "initial links are retained")

      const selectedRange = editor.getSelectedRange()
      const ticket = editor.replaceAttachmentFile(logicalId, file("B.txt", 2))
      check(ticket !== null && ticket.logicalId === logicalId, "ticket exposes the logical id")
      check(typeof ticket.version === "number" && ticket.version !== 1, "ticket exposes a fresh unique version")

      check(editor.getDocument().toString() === `${OBJECT_REPLACEMENT_CHARACTER}\n`, "attachment still occupies its single character")
      check(JSON.stringify(editor.getSelectedRange()) === JSON.stringify(selectedRange), "selection is unchanged")

      const state = editor.getAttachmentFileState(logicalId)
      check(state.status === "pending" && state.filename === "B.txt" && state.filesize === 2, "new file is pending")
      check(state.url === null && state.href === null && state.error === null, "pending file carries no old links")

      const figure = element.querySelector("[data-trix-attachment]")
      check(JSON.parse(figure.getAttribute("data-trix-attachment")).filename === "B.txt", "DOM shows the new filename")
      check(!!element.querySelector("progress"), "pending version renders a progress bar")
      check(!element.querySelector("a[href]"), "pending version renders no link")

      check(counts.add === 1 && counts.remove === 0 && counts.replace === 1, "only one replace event, no add/remove")
      check(replaceWrapper === wrapper, "replace event carries the same stable wrapper object")
      check(replaceTicket === ticket, "replace event carries the returned ticket")

      check(ticket.progress(40) === true, "valid progress accepted")
      check(Number(element.querySelector("progress").value) === 40, "progress is reflected in the DOM")
      check(ticket.progress(0) === true && ticket.progress(100) === true, "progress accepts the 0 and 100 boundaries")
      check(ticket.progress(101) === false, "progress over 100 rejected")
      check(ticket.progress(-1) === false, "negative progress rejected")
      check(ticket.progress("50") === false, "non-numeric progress rejected")
      check(ticket.progress(Number.NaN) === false, "NaN progress rejected")
      check(ticket.progress(Number.POSITIVE_INFINITY) === false, "infinite progress rejected")
      check(ticket.complete({ url: "", href: "/B.txt" }) === false, "complete requires a url")
      check(ticket.complete({ url: "/B.txt", href: "" }) === false, "complete requires an href")
      check(ticket.fail("") === false, "fail requires a message")

      check(editor.replaceAttachmentFile(999999, file("Z.txt", 1)) === null, "unknown logical id returns null")
      check(editor.getAttachmentFileState(999999) === null, "unknown logical id state is null")

      check(wrapper.attachment.getFilename() === "B.txt", "stable wrapper resolves to the live version")
      check(wrapper.id === logicalId, "wrapper identity stays stable")

      // Visible versus hidden settlement notifications on the real element.
      const ticketC = editor.replaceAttachmentFile(logicalId, file("C.txt", 3))
      const changesAtC = changeCount
      check(ticket.complete({ url: "/B.txt", href: "/B.txt" }) === true, "the now-hidden B version still completes")
      check(changeCount === changesAtC, "hidden settlement does not fire trix-change")
      check(editor.getAttachmentFileState(logicalId).filename === "C.txt", "the displayed attachment stays C")
      check(ticketC.complete({ url: "/C.txt", href: "/C.txt" }) === true, "the visible C version completes")
      check(changeCount > changesAtC, "visible settlement fires the normal change notification")
      check(element.querySelector("a[href='/C.txt']") !== null, "visible completion renders the C link")

      // Replaying the replacement history must not re-emit attachment events.
      editor.undo()
      editor.redo()
      check(counts.replace === 2, "undo/redo never re-fires trix-attachment-replace")
      check(counts.add === 1 && counts.remove === 0, "undo/redo never re-fires attachment-add/remove")
      check(editor.getAttachmentFileState(logicalId).url === "/C.txt", "redo keeps C's settled result without re-uploading")
    })
  } finally {
    element.remove()
  }
})

// 2. A -> B -> C round trip. B completes while hidden behind C; undo/redo
//    restores each settled result and the ready original A links.
test("A/B/C history round trip with the hidden B version settling first", async () => {
  const { editor } = makeHeadlessEditor()
  const attachment = readyAttachment("A")
  editor.insertAttachment(attachment)
  const logicalId = attachment.id

  await verify((check) => {
    const ticketB = editor.replaceAttachmentFile(logicalId, file("B.txt", 2))
    const ticketC = editor.replaceAttachmentFile(logicalId, file("C.txt", 3))
    const versionB = ticketB.version
    const versionC = ticketC.version
    check(new Set([ 1, versionB, versionC ]).size === 3, "versions are unique within the editor")

    check(editor.getAttachmentFileState(logicalId).filename === "C.txt", "C is currently visible")
    check(ticketB.complete({ url: "/B.txt", href: "/B.txt" }) === true, "hidden B completion is accepted")
    check(editor.getAttachmentFileState(logicalId).filename === "C.txt", "visible document stays C while B settles")
    check(editor.getAttachmentFileState(logicalId).status === "pending", "C remains pending")

    editor.undo()
    let state = editor.getAttachmentFileState(logicalId)
    check(state.version === versionB && state.status === "ready", "undo reveals the completed B")
    check(state.url === "/B.txt" && state.href === "/B.txt" && state.progress === 100, "B completion is restored")

    editor.undo()
    state = editor.getAttachmentFileState(logicalId)
    check(state.version === 1 && state.status === "ready", "second undo returns to the original A")
    check(state.filename === "A.txt" && state.url === "/A.txt", "original A filename and links are restored")

    editor.redo()
    state = editor.getAttachmentFileState(logicalId)
    check(state.version === versionB && state.url === "/B.txt", "redo replays the same completed B without re-uploading")
    editor.redo()
    state = editor.getAttachmentFileState(logicalId)
    check(state.version === versionC && state.status === "pending" && state.url === null, "redo returns to pending C")

    check(ticketB.complete({ url: "/other", href: "/other" }) === false, "ready B cannot complete twice")
    check(ticketB.fail("late") === false, "ready B cannot fail after completion")
    check(ticketB.progress(50) === false, "a ready version no longer accepts progress")

    const snapshot = editor.getAttachmentFileState(logicalId)
    const expectedKeys = [ "logicalId", "version", "status", "filename", "filesize", "contentType", "progress", "url", "href", "error" ]
    check(JSON.stringify(Object.keys(snapshot).sort()) === JSON.stringify(expectedKeys.slice().sort()), "snapshot has the exact documented keys")
  })
})

// 3. Discarding a redo branch permanently kills its tickets even when a later
//    file reuses the same name; reachable versions still settle, and settlement
//    never touches the undo/redo stacks.
test("discarded branch tickets die permanently; reachable versions still settle", async () => {
  const { editor } = makeHeadlessEditor()
  const attachment = readyAttachment("A")
  editor.insertAttachment(attachment)
  const logicalId = attachment.id

  await verify((check) => {
    const ticketB = editor.replaceAttachmentFile(logicalId, file("B.txt", 2))
    const ticketC = editor.replaceAttachmentFile(logicalId, file("C.txt", 3))

    editor.undo() // back to B; C is now only reachable through redo
    check(editor.getAttachmentFileState(logicalId).filename === "B.txt", "undo returns to B")

    // A new replacement here truncates the redo branch that held C.
    const ticketD = editor.replaceAttachmentFile(logicalId, file("C.txt", 4)) // same filename on purpose
    check(editor.getAttachmentFileState(logicalId).version === ticketD.version, "D is the live version")

    check(ticketC.progress(10) === false, "discarded C rejects progress")
    check(ticketC.complete({ url: "/C.txt", href: "/C.txt" }) === false, "discarded C rejects completion despite matching name")
    check(ticketC.fail("late") === false, "discarded C rejects failure")

    check(ticketB.complete({ url: "/B.txt", href: "/B.txt" }) === true, "still-reachable B can settle")
    check(editor.getAttachmentFileState(logicalId).filename === "C.txt", "D (reusing C's name) is unaffected by C's dead ticket")

    const undoDepth = editor.undoManager.undoEntries.length
    const redoDepth = editor.undoManager.redoEntries.length
    check(ticketD.progress(55) === true, "live D accepts progress")
    check(editor.undoManager.undoEntries.length === undoDepth, "progress adds no undo entry")
    check(editor.undoManager.redoEntries.length === redoDepth, "progress does not clear redo")
    check(ticketD.fail("boom") === true, "live D can fail")
    const failed = editor.getAttachmentFileState(logicalId)
    check(failed.status === "failed" && failed.error === "boom" && failed.filename === "C.txt", "failure keeps the new file info")
    check(failed.url === null, "a failed version keeps no link and does not roll back")
    check(editor.undoManager.undoEntries.length === undoDepth, "failure adds no undo entry")
    check(ticketD.progress(90) === false, "a failed version no longer accepts progress")
    check(ticketD.complete({ url: "/D", href: "/D" }) === false, "a failed version cannot later complete")
    check(ticketD.fail("again") === false, "failure is terminal and cannot be repeated")
  })
})

// 4. Caption survives replacement and history travel; real deletion keeps
//    normal undo semantics while a deleted version settles without returning;
//    loading a new document invalidates every old ticket.
test("caption editing, delete/restore settlement and new-document invalidation", async () => {
  const element = await createEditor()
  const editor = element.editor
  let wrapper
  let removes = 0
  let adds = 0
  element.addEventListener("trix-attachment-add", (event) => { adds++; wrapper = event.attachment })
  element.addEventListener("trix-attachment-remove", () => removes++)

  try {
    const attachment = readyAttachment("A")
    editor.insertAttachment(attachment)
    const logicalId = attachment.id
    const pieceRange = editor.getDocument().getRangeOfAttachment(attachment)
    editor.setSelectedRange(pieceRange)
    editor.activateAttribute("caption", "Keep this caption")

    await verify((check) => {
      const ticketB = editor.replaceAttachmentFile(logicalId, file("B.txt", 2))
      const piece = editor.getDocument().getAttachmentPieceForAttachment(editor.composition.getAttachmentByLogicalId(logicalId))
      check(piece.getCaption() === "Keep this caption", "caption survives the file replacement")

      editor.undo()
      check(editor.getDocument().getAttachmentPieces()[0].getCaption() === "Keep this caption", "caption survives undo")
      editor.redo()
      check(editor.getDocument().getAttachmentPieces()[0].getCaption() === "Keep this caption", "caption survives redo")

      const undoDepth = editor.undoManager.undoEntries.length
      check(ticketB.progress(80) === true, "settlement while present is accepted")
      check(editor.getDocument().getAttachmentPieces()[0].getCaption() === "Keep this caption", "settlement does not alter caption history")
      check(editor.undoManager.undoEntries.length === undoDepth, "settlement adds no undo entry")

      // Genuine deletion through the stable wrapper.
      wrapper.remove()
      check(removes === 1, "real removal fires attachment-remove")
      check(editor.getAttachmentFileState(logicalId) === null, "deleted attachment has no visible file state")
      check(ticketB.fail("network down") === true, "a deleted-but-restorable version still accepts settlement")
      check(editor.getAttachmentFileState(logicalId) === null, "settlement while deleted does not re-insert the attachment")

      editor.undo()
      const restored = editor.getAttachmentFileState(logicalId)
      check(restored !== null && restored.filename === "B.txt", "undo restores the deleted attachment")
      check(restored.status === "failed" && restored.error === "network down", "the late settlement is waiting on restore")
      check(adds === 2, "undo of a real deletion re-fires attachment-add, as in ordinary Trix semantics")
      check(editor.getDocument().getAttachmentPieces()[0].getCaption() === "Keep this caption", "caption survives delete/restore")

      // Brand-new documents invalidate every ticket from the old document.
      editor.loadHTML("<p>fresh document</p>")
      check(ticketB.progress(99) === false, "loadHTML invalidates old tickets")
      check(editor.getAttachmentFileState(logicalId) === null, "old logical id is gone after loadHTML")

      const attachmentD = readyAttachment("D")
      editor.insertAttachment(attachmentD)
      const ticketD = editor.replaceAttachmentFile(attachmentD.id, file("E.txt", 5))
      editor.loadDocument(new Trix.Document())
      check(ticketD.progress(10) === false, "loadDocument invalidates tickets from the previous document")
      check(editor.getAttachmentFileState(attachmentD.id) === null, "attachment is gone after loadDocument")

      const attachmentF = readyAttachment("F")
      editor.insertAttachment(attachmentF)
      const ticketF = editor.replaceAttachmentFile(attachmentF.id, file("G.txt", 6))
      editor.loadJSON({ document: editor.getDocument().toJSON(), selectedRange: [ 0, 0 ] })
      check(ticketF.progress(10) === false, "loadJSON invalidates tickets from the previous document")
      check(editor.getAttachmentFileState(attachmentF.id) === null, "attachment is gone after loadJSON")
    })
  } finally {
    element.remove()
  }
})
