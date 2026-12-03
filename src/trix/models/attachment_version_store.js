import Attachment from "trix/models/attachment"
import AttachmentVersion from "trix/models/attachment_version"
import AttachmentFileTicket from "trix/models/attachment_file_ticket"

// Owns the file-version timeline behind logical attachments.
//
// The composition's undo history decides which Attachment object is visible;
// this store keeps every reachable AttachmentVersion (and its backing
// Attachment) so an upload can settle independently of whether its version is
// currently displayed. Versions only become permanently invalid when their
// history branch is discarded or when the editor starts a brand-new document.
export default class AttachmentVersionStore {
  constructor(composition) {
    this.composition = composition
    this.logicalAttachments = {}
    this.nextVersionNumber = 1
  }

  allocateVersionNumber() {
    return this.nextVersionNumber++
  }

  // Tracking --------------------------------------------------------------

  // Registers an attachment that entered the composition. A brand-new
  // attachment becomes version 1; an attachment carrying version metadata is
  // re-pointed / reactivated when undo, redo or a swap brings it back.
  registerAttachment(attachment) {
    if (attachment.trixVersionStore && attachment.trixVersionStore !== this) return

    const logicalId = attachment.trixLogicalId || attachment.id
    let logical = this.logicalAttachments[logicalId]

    if (!logical) {
      logical = this.createLogicalAttachment(logicalId, attachment)
      this.logicalAttachments[logicalId] = logical
    }

    attachment.trixLogicalId = logicalId
    attachment.trixVersionStore = this
    if (attachment.trixVersionNumber == null) {
      attachment.trixVersionNumber = this.allocateVersionNumber()
    }

    logical.attachments[attachment.trixVersionNumber] = attachment
    logical.currentVersionNumber = attachment.trixVersionNumber
    logical.present = true

    Object.values(logical.versions).forEach((version) => version.reactivate())
    return logical
  }

  createLogicalAttachment(logicalId, attachment) {
    const version = this.createInitialVersion(attachment)
    version.logicalId = logicalId

    attachment.trixVersionNumber = version.versionNumber
    attachment.trixLogicalId = logicalId

    return {
      logicalId,
      present: true,
      currentVersionNumber: version.versionNumber,
      versions: { [version.versionNumber]: version },
      attachments: { [version.versionNumber]: attachment },
    }
  }

  createInitialVersion(attachment) {
    const version = new AttachmentVersion({
      filename: attachment.getFilename(),
      filesize: attachment.getFilesize(),
      contentType: attachment.getContentType(),
    })
    version.versionNumber = this.allocateVersionNumber()
    if (attachment.getURL() || attachment.getHref()) {
      // An attachment that already carries a link is the ready initial
      // version, so its original filename and links survive history travel.
      version.status = AttachmentVersion.statuses.READY
      version.progress = 100
      version.url = attachment.getURL() ?? null
      version.href = attachment.getHref() ?? null
    }
    return version
  }

  // Genuine deletion keeps the versions reachable through undo, but the
  // logical attachment is no longer present in the document. Settling one of
  // its versions must never re-insert it.
  attachmentWasRemoved(attachment) {
    const logical = this.logicalAttachments[attachment.trixLogicalId]
    if (logical) logical.present = false
  }

  // Replacement -----------------------------------------------------------

  attachmentIsTracked(logicalId) {
    return this.logicalAttachments[logicalId] != null
  }

  // Creates the pending file version and its backing attachment, discarding
  // any redo-only versions of this logical attachment first.
  prepareReplacement(logicalId, file) {
    const logical = this.logicalAttachments[logicalId]
    if (!logical || logical.present === false) return null

    // A new replacement clears the redo timeline: versions ahead of the
    // current one are no longer reachable and their tickets die permanently,
    // even if a later version reuses the same filename.
    Object.keys(logical.versions).forEach((key) => {
      const versionNumber = Number(key)
      if (versionNumber > logical.currentVersionNumber) {
        logical.versions[versionNumber].deactivate()
        delete logical.versions[versionNumber]
        delete logical.attachments[versionNumber]
      }
    })

    const version = AttachmentVersion.forFile(file)
    version.logicalId = logicalId
    version.versionNumber = this.allocateVersionNumber()
    logical.versions[version.versionNumber] = version

    const attachment = Attachment.attachmentForFile(file)
    attachment.trixLogicalId = logicalId
    attachment.trixVersionNumber = version.versionNumber
    attachment.trixVersionStore = this
    logical.attachments[version.versionNumber] = attachment

    logical.currentVersionNumber = version.versionNumber

    const ticket = new AttachmentFileTicket({
      logicalId,
      version: version.versionNumber,
      versionStore: this,
    })
    return { version, ticket, attachment }
  }

  // Ticket settlement -----------------------------------------------------

  applyTicketProgress(ticket, value) {
    const version = this.versionForTicket(ticket)
    if (!version || !version.setProgress(value)) return false
    this.reflectVersion(version)
    return true
  }

  applyTicketCompletion(ticket, { url, href }) {
    const version = this.versionForTicket(ticket)
    if (!version || !version.complete({ url, href })) return false
    this.reflectVersion(version)
    return true
  }

  applyTicketFailure(ticket, message) {
    const version = this.versionForTicket(ticket)
    if (!version || !version.fail(message)) return false
    this.reflectVersion(version)
    return true
  }

  versionForTicket(ticket) {
    if (ticket?.versionStore !== this) return null
    const logical = this.logicalAttachments[ticket.logicalId]
    return logical?.versions[ticket.version] || null
  }

  // Keeps a version in step when an attachment is mutated through the legacy
  // ManagedAttachment API (setAttributes) rather than a ticket. Only pending
  // versions are reconciled; ticket-driven terminal state is authoritative.
  reconcileAttachment(attachment) {
    const logical = this.logicalAttachments[attachment.trixLogicalId]
    const version = logical?.versions[attachment.trixVersionNumber]
    if (!version || !version.isPending()) return

    const url = attachment.getURL?.()
    const href = attachment.getHref?.()
    if (isNonEmptyString(url) && isNonEmptyString(href)) {
      version.status = AttachmentVersion.statuses.READY
      version.url = url
      version.href = href
      version.progress = 100
      version.error = null
    } else {
      const error = attachment.getAttributes?.().error
      if (isNonEmptyString(error)) version.error = error
    }
  }

  // Mirrors the settled version state onto its backing Attachment. The
  // attachment's delegate is the composition only while its version is on
  // screen, so visible settlements drive the usual attachment edit/change
  // notifications and hidden or deleted versions settle silently.
  reflectVersion(version) {
    const logical = this.logicalAttachments[version.logicalId]
    const attachment = logical?.attachments[version.versionNumber]
    if (!attachment) return

    if (version.status === AttachmentVersion.statuses.READY) {
      attachment.setUploadProgress(100)
      attachment.setAttributes({ url: version.url, href: version.href })
    } else if (version.status === AttachmentVersion.statuses.FAILED) {
      attachment.setAttributes({ error: version.error })
    } else {
      attachment.setUploadProgress(version.progress)
    }
  }

  // Snapshots -------------------------------------------------------------

  getFileState(logicalId) {
    const logical = this.logicalAttachments[logicalId]
    if (!logical || logical.present === false) return null

    const visibleAttachment = this.composition.getAttachmentByLogicalId(logicalId)
    if (!visibleAttachment) return null

    const version = logical.versions[visibleAttachment.trixVersionNumber]
    if (!version) return null

    return { logicalId, version: version.versionNumber, ...version.getSnapshot() }
  }

  // Document lifecycle ----------------------------------------------------

  // Starting a brand-new document invalidates every outstanding ticket.
  invalidateAll() {
    Object.values(this.logicalAttachments).forEach((logical) => {
      Object.values(logical.versions).forEach((version) => version.deactivate())
    })
    this.logicalAttachments = {}
  }
}

const isNonEmptyString = (value) => typeof value === "string" && value.length > 0
