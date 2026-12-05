describe('hx-confirm-context independent submission context', function() {
  var server
  var confirmHandler
  var pending
  var tracked

  beforeEach(function() {
    server = makeServer()
    clearWorkArea()
    htmx.config.confirmContext = false
    pending = []
    tracked = {}
    // Simulates a page-owned confirmation layer: take over htmx:confirm and park
    // every activation's detail until the test resolves the matching modal.
    confirmHandler = function(evt) {
      var id = evt.detail.elt && evt.detail.elt.id
      if (!tracked[id]) {
        return
      }
      evt.preventDefault()
      pending.push(evt.detail)
    }
    htmx.on('htmx:confirm', confirmHandler)
  })

  afterEach(function() {
    htmx.off('htmx:confirm', confirmHandler)
    htmx.config.confirmContext = false
    server.restore()
    clearWorkArea()
  })

  function track(formId) {
    tracked[formId] = true
  }

  function detailsFor(formId) {
    return pending.filter(function(detail) {
      return detail.elt.id === formId
    })
  }

  function respondAll() {
    server.respond()
  }

  it('restores each trigger button and frozen values when confirmations resolve out of order', function() {
    server.respondWith('POST', '/save-draft', function(xhr) {
      xhr.respond(204, {}, '')
    })
    server.respondWith('POST', '/publish', function(xhr) {
      xhr.respond(204, {}, '')
    })

    track('cc-out-of-order')
    make('<form id="cc-out-of-order" hx-post="/form-default" hx-confirm-context="true">' +
      '<input id="cc-title" name="title" value="draft-title">' +
      '<input id="cc-note" name="note" value="draft-note">' +
      '<button id="cc-save" type="submit" name="action" value="save-draft" formaction="/save-draft" formmethod="post">Save draft</button>' +
      '<button id="cc-publish" type="submit" name="action" value="publish" formaction="/publish" formmethod="post">Publish</button>' +
      '</form>')

    byId('cc-save').click()
    var saveDetail = detailsFor('cc-out-of-order')[0]
    saveDetail.should.be.an('object')
    saveDetail.context.should.exist
    saveDetail.context.button.should.deep.equal({
      name: 'action',
      value: 'save-draft',
      formAction: '/save-draft',
      formMethod: 'post',
      formNoValidate: false
    })

    // The confirmation modal is open for the first activation: edit fields and
    // remove its trigger button before the modal is resolved.
    byId('cc-title').value = 'title-edited-while-waiting'
    byId('cc-note').value = 'note-edited-while-waiting'
    byId('cc-save').remove()

    byId('cc-publish').click()
    var publishDetail = detailsFor('cc-out-of-order')[1]
    publishDetail.context.button.value.should.equal('publish')
    publishDetail.context.button.formAction.should.equal('/publish')

    // Further edits land after the publish snapshot was captured.
    byId('cc-title').value = 'title-later-edit'

    // Confirm the LATER activation first. Its snapshot was taken after the first
    // round of edits but before this second round, so it must use those values.
    publishDetail.issueRequest(true)
    server.requests.length.should.equal(1)
    var publishRequest = server.requests[0]
    publishRequest.url.should.equal('/publish')
    getParameters(publishRequest).should.deep.equal({
      title: 'title-edited-while-waiting',
      note: 'note-edited-while-waiting',
      action: 'publish'
    })

    // The same issueRequest callback must be idempotent.
    publishDetail.issueRequest(true)
    publishDetail.issueRequest(true)
    server.requests.length.should.equal(1)

    respondAll()

    // Now resolve the EARLIER save activation; its button is gone and the fields
    // have changed, but its own context must be restored.
    saveDetail.issueRequest(true)
    server.requests.length.should.equal(2)
    var saveRequest = server.requests[1]
    saveRequest.url.should.equal('/save-draft')
    getParameters(saveRequest).should.deep.equal({
      title: 'draft-title',
      note: 'draft-note',
      action: 'save-draft'
    })
    respondAll()
  })

  it('sends no request when confirmation is cancelled and retries with a fresh context', function() {
    server.respondWith('POST', '/retry-save', function(xhr) {
      xhr.respond(204, {}, '')
    })

    track('cc-cancel-retry')
    make('<form id="cc-cancel-retry" hx-post="/form-default" hx-confirm-context="true">' +
      '<input name="title" value="retry-title">' +
      '<button id="cc-retry-save" type="submit" name="action" value="save-draft" formaction="/retry-save">Save draft</button>' +
      '</form>')

    byId('cc-retry-save').click()
    var firstDetail = detailsFor('cc-cancel-retry')[0]
    firstDetail.context.should.exist
    server.requests.length.should.equal(0)

    // The user dismisses the confirmation layer (no issueRequest call) and clicks
    // the button again to retry.
    byId('cc-retry-save').click()
    var retryDetails = detailsFor('cc-cancel-retry')
    retryDetails.length.should.equal(2)
    retryDetails[1].context.should.not.equal(firstDetail.context)

    retryDetails[1].issueRequest(true)
    server.requests.length.should.equal(1)
    server.requests[0].url.should.equal('/retry-save')
    getParameters(server.requests[0]).should.deep.equal({
      title: 'retry-title',
      action: 'save-draft'
    })
    respondAll()
  })

  it('captures a submit button associated with the form via form= outside the form element', function() {
    server.respondWith('POST', '/outside-publish', function(xhr) {
      xhr.respond(204, {}, '')
    })
    server.respondWith('POST', '/inside-save', function(xhr) {
      xhr.respond(204, {}, '')
    })

    track('cc-external-form')
    make('<form id="cc-external-form" hx-post="/form-default" hx-confirm-context="true">' +
      '<input name="title" value="associated-form-title">' +
      '<button id="cc-inside-save" type="submit" name="action" value="inside-save" formaction="/inside-save">Save draft</button>' +
      '</form>' +
      '<button id="cc-outside-publish" type="submit" form="cc-external-form" name="action" value="outside-publish" formaction="/outside-publish">Publish</button>')

    byId('cc-inside-save').click()
    byId('cc-outside-publish').click()
    var details = detailsFor('cc-external-form')
    details.length.should.equal(2)

    var outsideDetail = details[1]
    outsideDetail.context.button.name.should.equal('action')
    outsideDetail.context.button.value.should.equal('outside-publish')
    outsideDetail.context.button.formAction.should.equal('/outside-publish')

    // Resolve the outside (later) activation first.
    outsideDetail.issueRequest(true)
    server.requests.length.should.equal(1)
    server.requests[0].url.should.equal('/outside-publish')
    getParameters(server.requests[0]).should.deep.equal({
      title: 'associated-form-title',
      action: 'outside-publish'
    })
    respondAll()

    details[0].issueRequest(true)
    server.requests.length.should.equal(2)
    server.requests[1].url.should.equal('/inside-save')
    getParameters(server.requests[1]).should.deep.equal({
      title: 'associated-form-title',
      action: 'inside-save'
    })
    respondAll()
  })

  it('does not create a resumable context when native validation fails', function() {
    server.respondWith('POST', '/validation-save', function(xhr) {
      xhr.respond(204, {}, '')
    })

    track('cc-validation')
    var halted = []
    var haltedHandler = function(evt) {
      if (evt.detail.elt && evt.detail.elt.id === 'cc-validation') {
        halted.push(evt.detail)
      }
    }
    htmx.on('htmx:validation:halted', haltedHandler)

    try {
      make('<form id="cc-validation" hx-post="/form-default" hx-confirm-context="true">' +
        '<input id="cc-required" name="title" required value="">' +
        '<button id="cc-validation-save" type="submit" name="action" value="save-draft" formaction="/validation-save">Save</button>' +
        '</form>')

      var form = byId('cc-validation')
      var button = byId('cc-validation-save')
      button.focus()
      button.dispatchEvent(new Event('focusin', { bubbles: true }))
      form.dispatchEvent(new Event('submit', { bubbles: true, cancelable: true }))

      halted.length.should.equal(1)
      halted[0].errors.length.should.equal(1)
      detailsFor('cc-validation').length.should.equal(0)
      server.requests.length.should.equal(0)

      // After the user fixes the field the same trigger path produces a context.
      byId('cc-required').value = 'now-valid'
      form.dispatchEvent(new Event('submit', { bubbles: true, cancelable: true }))
      var details = detailsFor('cc-validation')
      details.length.should.equal(1)
      details[0].issueRequest(true)
      server.requests.length.should.equal(1)
      server.requests[0].url.should.equal('/validation-save')
      getParameters(server.requests[0]).should.deep.equal({
        title: 'now-valid',
        action: 'save-draft'
      })
      respondAll()
    } finally {
      htmx.off('htmx:validation:halted', haltedHandler)
    }
  })

  it('keeps the original live value timing when the option is not enabled', function() {
    server.respondWith('POST', '/legacy-save', function(xhr) {
      xhr.respond(204, {}, '')
    })
    server.respondWith('POST', '/legacy-publish', function(xhr) {
      xhr.respond(204, {}, '')
    })

    track('cc-legacy')
    make('<form id="cc-legacy" hx-post="/form-default">' +
      '<input name="title" value="legacy-title">' +
      '<button id="cc-legacy-save" type="submit" name="action" value="save-draft" formaction="/legacy-save">Save draft</button>' +
      '<button id="cc-legacy-publish" type="submit" name="action" value="publish" formaction="/legacy-publish">Publish</button>' +
      '</form>')

    byId('cc-legacy-save').click()
    byId('cc-legacy-publish').click()
    var details = detailsFor('cc-legacy')
    details.length.should.equal(2)
    should.not.exist(details[0].context)
    should.not.exist(details[1].context)

    // Resolve the later publish first...
    details[1].issueRequest(true)
    server.requests[0].url.should.equal('/legacy-publish')
    getParameters(server.requests[0]).should.deep.equal({
      title: 'legacy-title',
      action: 'publish'
    })
    respondAll()

    // ...then the earlier save resume still reads the shared lastButtonClicked,
    // exactly as htmx behaved before the opt-in context existed.
    details[0].issueRequest(true)
    server.requests[1].url.should.equal('/legacy-publish')
    getParameters(server.requests[1]).should.deep.equal({
      title: 'legacy-title',
      action: 'publish'
    })
    respondAll()
  })

  it('supports enabling globally through htmx.config.confirmContext and opting out per form', function() {
    server.respondWith('POST', '/config-on-save', function(xhr) {
      xhr.respond(204, {}, '')
    })
    server.respondWith('POST', '/attr-off-save', function(xhr) {
      xhr.respond(204, {}, '')
    })

    htmx.config.confirmContext = true

    track('cc-config-on')
    make('<form id="cc-config-on" hx-post="/config-on">' +
      '<input name="title" value="config-title">' +
      '<button id="cc-config-on-btn" type="submit" name="action" value="save-draft" formaction="/config-on-save">Save</button>' +
      '</form>')
    byId('cc-config-on-btn').click()
    var onDetails = detailsFor('cc-config-on')
    onDetails.length.should.equal(1)
    onDetails[0].context.should.exist
    onDetails[0].issueRequest(true)
    server.requests[0].url.should.equal('/config-on-save')
    getParameters(server.requests[0]).should.deep.equal({ title: 'config-title', action: 'save-draft' })
    respondAll()

    track('cc-attr-off')
    make('<form id="cc-attr-off" hx-post="/attr-off" hx-confirm-context="false">' +
      '<input name="title" value="attr-off-title">' +
      '<button id="cc-attr-off-btn" type="submit" name="action" value="save-draft" formaction="/attr-off-save">Save</button>' +
      '</form>')
    byId('cc-attr-off-btn').click()
    var offDetails = detailsFor('cc-attr-off')
    offDetails.length.should.equal(1)
    should.not.exist(offDetails[0].context)
    offDetails[0].issueRequest(true)
    server.requests[1].url.should.equal('/attr-off-save')
    getParameters(server.requests[1]).should.deep.equal({ title: 'attr-off-title', action: 'save-draft' })
    respondAll()
  })

  it('keeps File objects as the original object in the snapshot and multipart body', function() {
    server.respondWith('POST', '/file-upload', function(xhr) {
      xhr.respond(204, {}, '')
    })

    track('cc-files')
    make('<form id="cc-files" hx-post="/file-default" enctype="multipart/form-data" hx-confirm-context="true">' +
      '<input name="description" value="file-description">' +
      '<input id="cc-file" name="attachment" type="file">' +
      '<button id="cc-file-save" type="submit" name="action" value="save-draft" formaction="/file-upload">Upload</button>' +
      '</form>')

    var file = new File(['this-is-the-file-content'], 'draft.txt', { type: 'text/plain' })
    var dataTransfer = new DataTransfer()
    dataTransfer.items.add(file)
    byId('cc-file').files = dataTransfer.files

    byId('cc-file-save').click()
    var detail = detailsFor('cc-files')[0]
    detail.context.should.exist
    detail.context.formData.get('attachment').should.equal(file)
    detail.context.formData.get('description').should.equal('file-description')

    detail.issueRequest(true)
    server.requests.length.should.equal(1)
    var xhr = server.requests[0]
    xhr.url.should.equal('/file-upload')
    xhr.requestBody.should.be.instanceOf(FormData)
    xhr.requestBody.get('attachment').should.equal(file)
    xhr.requestBody.get('description').should.equal('file-description')
    respondAll()
  })
})
