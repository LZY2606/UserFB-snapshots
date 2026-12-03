import BasicObject from "trix/core/basic_object"

// Public handle returned by editor.replaceAttachmentFile(). The application
// uses the ticket to report upload progress and the final result for one
// specific file version. Every mutating method reports whether the update was
// accepted; rejected updates (invalid arguments, terminal or discarded
// versions) have no side effects.
export default class AttachmentFileTicket extends BasicObject {
  constructor({ logicalId, version, versionStore }) {
    super(...arguments)
    // versionStore is an internal, non-enumerable back-reference; logicalId
    // and version are the read-only values exposed to the application.
    Object.defineProperty(this, "versionStore", { value: versionStore })
    Object.defineProperty(this, "logicalId", { value: logicalId, enumerable: true })
    Object.defineProperty(this, "version", { value: version, enumerable: true })
  }

  progress(value) {
    return this.versionStore.applyTicketProgress(this, value)
  }

  complete({ url, href } = {}) {
    return this.versionStore.applyTicketCompletion(this, { url, href })
  }

  fail(message) {
    return this.versionStore.applyTicketFailure(this, message)
  }
}
