import TrixObject from "trix/core/object"

// One immutable file revision behind a single logical attachment.
//
// The document history (undo/redo) chooses which version is visible, while the
// upload of that version settles independently on its own timeline. A version
// starts "pending" and can transition to a terminal "ready" or "failed" state
// exactly once. Updates arriving after the terminal state, or after the editor
// has discarded the history branch that owned the version, are rejected.
export default class AttachmentVersion extends TrixObject {
  static statuses = {
    PENDING: "pending",
    READY: "ready",
    FAILED: "failed",
  }

  static forFile(file) {
    return new this({
      filename: file?.name ?? "",
      filesize: file?.size,
      contentType: file?.type ?? "",
    })
  }

  constructor(attributes = {}) {
    super(...arguments)
    this.status = this.constructor.statuses.PENDING
    this.progress = 0
    this.url = null
    this.href = null
    this.error = null
    this.filename = attributes.filename ?? ""
    this.filesize = attributes.filesize
    this.contentType = attributes.contentType ?? ""
    this.active = true
  }

  isPending() {
    return this.status === this.constructor.statuses.PENDING
  }

  deactivate() {
    this.active = false
  }

  reactivate() {
    this.active = true
  }

  setProgress(value) {
    if (!this.acceptsUpdate()) return false
    if (typeof value !== "number" || !Number.isFinite(value) || value < 0 || value > 100) return false
    if (value === this.progress) return true
    this.progress = value
    return true
  }

  complete({ url, href } = {}) {
    if (!this.acceptsUpdate()) return false
    if (!isNonEmptyString(url) || !isNonEmptyString(href)) return false
    this.status = this.constructor.statuses.READY
    this.url = url
    this.href = href
    this.progress = 100
    this.error = null
    return true
  }

  fail(message) {
    if (!this.acceptsUpdate()) return false
    if (!isNonEmptyString(message)) return false
    this.status = this.constructor.statuses.FAILED
    this.error = message
    return true
  }

  // A ticket may only settle a version while it is still reachable through the
  // editor's history and the version has not already reached a terminal state.
  acceptsUpdate() {
    return this.active && this.isPending()
  }

  getSnapshot() {
    return {
      status: this.status,
      filename: this.filename,
      filesize: this.filesize,
      contentType: this.contentType,
      progress: this.progress,
      url: this.url,
      href: this.href,
      error: this.error,
    }
  }
}

const isNonEmptyString = (value) => typeof value === "string" && value.length > 0
