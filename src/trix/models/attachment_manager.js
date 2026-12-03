import ManagedAttachment from "trix/models/managed_attachment"
import BasicObject from "trix/core/basic_object"

export default class AttachmentManager extends BasicObject {
  constructor(attachments = []) {
    super(...arguments)
    this.managedAttachments = {}
    Array.from(attachments).forEach((attachment) => {
      this.manageAttachment(attachment)
    })
  }

  // Optional hook the editor installs so a stable wrapper can always resolve
  // the file version currently displayed in the document.
  setDocumentProvider(documentProvider) {
    this.documentProvider = documentProvider
  }

  getAttachments() {
    const result = []
    for (const logicalId in this.managedAttachments) {
      result.push(this.managedAttachments[logicalId].managedAttachment)
    }
    return result
  }

  static logicalIdForAttachment(attachment) {
    return attachment.trixLogicalId ?? attachment.id
  }

  manageAttachment(attachment) {
    const logicalId = this.constructor.logicalIdForAttachment(attachment)
    const entry = this.managedAttachments[logicalId]
    if (entry) {
      // The wrapper object is stable across file versions; just remember the
      // newest backing attachment we have seen.
      entry.attachment = attachment
      return entry.managedAttachment
    }

    const managedAttachment = new ManagedAttachment(this, attachment, logicalId)
    this.managedAttachments[logicalId] = { managedAttachment, attachment }
    return managedAttachment
  }

  attachmentIsManaged(attachment) {
    return this.constructor.logicalIdForAttachment(attachment) in this.managedAttachments
  }

  currentAttachmentForLogicalId(logicalId) {
    const entry = this.managedAttachments[logicalId]
    if (!entry) return null
    return this.documentProvider?.(logicalId) || entry.attachment
  }

  requestRemovalOfAttachment(attachment) {
    if (this.attachmentIsManaged(attachment)) {
      return this.delegate?.attachmentManagerDidRequestRemovalOfAttachment?.(attachment)
    }
  }

  unmanageAttachment(attachment) {
    const logicalId = this.constructor.logicalIdForAttachment(attachment)
    const entry = this.managedAttachments[logicalId]
    delete this.managedAttachments[logicalId]
    return entry?.managedAttachment
  }
}
