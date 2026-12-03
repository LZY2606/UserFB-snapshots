import "trix/models/attachment"
import BasicObject from "trix/core/basic_object"

// Public, stable wrapper for a logical attachment. The wrapper object and its
// id never change when the underlying file is replaced; every property access
// resolves to the file version currently displayed in the document so callers
// always observe live state.
export default class ManagedAttachment extends BasicObject {
  constructor(attachmentManager, attachment, logicalId = attachment.id) {
    super(...arguments)
    this.attachmentManager = attachmentManager
    this.logicalId = logicalId
    this.id = logicalId
    this.lastAttachment = attachment
  }

  get attachment() {
    // Resolve the live file version while the attachment is in the document;
    // fall back to the last known version after it is unmanaged (e.g. a real
    // removal the application keeps a reference to).
    const attachment = this.attachmentManager.currentAttachmentForLogicalId(this.logicalId)
    if (attachment) this.lastAttachment = attachment
    return attachment || this.lastAttachment
  }

  get file() {
    return this.attachment?.file
  }

  remove() {
    const attachment = this.attachment
    if (attachment) {
      return this.attachmentManager.requestRemovalOfAttachment(attachment)
    }
  }
}

ManagedAttachment.proxyMethod("attachment.getAttribute")
ManagedAttachment.proxyMethod("attachment.hasAttribute")
ManagedAttachment.proxyMethod("attachment.setAttribute")
ManagedAttachment.proxyMethod("attachment.getAttributes")
ManagedAttachment.proxyMethod("attachment.setAttributes")
ManagedAttachment.proxyMethod("attachment.isPending")
ManagedAttachment.proxyMethod("attachment.isPreviewable")
ManagedAttachment.proxyMethod("attachment.getURL")
ManagedAttachment.proxyMethod("attachment.getPreviewURL")
ManagedAttachment.proxyMethod("attachment.setPreviewURL")
ManagedAttachment.proxyMethod("attachment.getHref")
ManagedAttachment.proxyMethod("attachment.getFilename")
ManagedAttachment.proxyMethod("attachment.getFilesize")
ManagedAttachment.proxyMethod("attachment.getFormattedFilesize")
ManagedAttachment.proxyMethod("attachment.getExtension")
ManagedAttachment.proxyMethod("attachment.getContentType")
ManagedAttachment.proxyMethod("attachment.getFile")
ManagedAttachment.proxyMethod("attachment.setFile")
ManagedAttachment.proxyMethod("attachment.releaseFile")
ManagedAttachment.proxyMethod("attachment.getUploadProgress")
ManagedAttachment.proxyMethod("attachment.setUploadProgress")
