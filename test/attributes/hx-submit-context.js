describe('hx-submit-context attribute', function() {
  beforeEach(function() {
    this.server = makeServer()
    clearWorkArea()
  })
  afterEach(function() {
    this.server.restore()
    clearWorkArea()
  })

  // collects htmx:confirm details instead of confirming immediately,
  // mimicking a page-owned async confirmation dialog
  function collectConfirmations(pending) {
    return htmx.on('htmx:confirm', function(evt) {
      evt.preventDefault()
      pending.push(evt.detail)
    })
  }

  it('resumes out-of-order confirmations with the submit context of each triggering button', function() {
    this.server.respondWith('POST', '/save', 'saved')
    this.server.respondWith('POST', '/publish', 'published')
    var form = make(
      '<form hx-post="/default" hx-submit-context="true">' +
      '  <input type="text" name="memo" value="initial">' +
      '  <button type="submit" name="action" value="save" formaction="/save">Save Draft</button>' +
      '  <button type="submit" name="action" value="publish" formaction="/publish" formmethod="post">Publish</button>' +
      '</form>')
    var pending = []
    var handler = collectConfirmations(pending)
    try {
      var saveBtn = form.querySelector('button[value="save"]')
      var publishBtn = form.querySelector('button[value="publish"]')
      saveBtn.click()
      publishBtn.click()
      pending.length.should.equal(2)

      // mutate the DOM while both confirmations are still pending: the snapshots must not notice
      form.querySelector('input[name="memo"]').value = 'changed'
      saveBtn.remove()

      // confirm the second (publish) submission first
      pending[1].issueRequest(true)
      this.server.respond()
      // then confirm the first (save) submission
      pending[0].issueRequest(true)
      this.server.respond()

      this.server.requests.length.should.equal(2)
      this.server.requests[0].url.should.equal('/publish')
      getParameters(this.server.requests[0]).should.deep.equal({ memo: 'initial', action: 'publish' })
      this.server.requests[1].url.should.equal('/save')
      getParameters(this.server.requests[1]).should.deep.equal({ memo: 'initial', action: 'save' })
    } finally {
      htmx.off('htmx:confirm', handler)
    }
  })

  it('sends nothing when confirmation is cancelled, and issues a retried request only once', function() {
    this.server.respondWith('POST', '/save', 'saved')
    var form = make(
      '<form hx-post="/default" hx-submit-context="true">' +
      '  <input type="text" name="memo" value="initial">' +
      '  <button type="submit" name="action" value="save" formaction="/save">Save Draft</button>' +
      '</form>')
    var pending = []
    var handler = collectConfirmations(pending)
    try {
      var saveBtn = form.querySelector('button[value="save"]')

      // first attempt is cancelled: issueRequest is never called
      saveBtn.click()
      pending.length.should.equal(1)
      this.server.respond()
      this.server.requests.length.should.equal(0)

      // retry, confirm, and accidentally confirm the same detail a second time
      saveBtn.click()
      pending.length.should.equal(2)
      pending[1].issueRequest(true)
      pending[1].issueRequest(true)
      this.server.respond()

      this.server.requests.length.should.equal(1)
      this.server.requests[0].url.should.equal('/save')
      getParameters(this.server.requests[0]).should.deep.equal({ memo: 'initial', action: 'save' })
    } finally {
      htmx.off('htmx:confirm', handler)
    }
  })

  it('captures the submit context of an associated submit button outside the form', function() {
    this.server.respondWith('POST', '/external', 'done')
    var form = make(
      '<form id="ext-form" hx-post="/default" hx-submit-context="true">' +
      '  <input type="text" name="memo" value="external">' +
      '</form>')
    var btn = make('<button type="submit" form="ext-form" name="action" value="ext" formaction="/external">Go</button>')
    var pending = []
    var handler = collectConfirmations(pending)
    try {
      btn.click()
      pending.length.should.equal(1)

      // remove the associated button while the confirmation is pending
      btn.remove()

      pending[0].issueRequest(true)
      this.server.respond()

      this.server.requests.length.should.equal(1)
      this.server.requests[0].url.should.equal('/external')
      getParameters(this.server.requests[0]).should.deep.equal({ memo: 'external', action: 'ext' })
      // the form itself was never submitted directly
      form.should.exist
    } finally {
      htmx.off('htmx:confirm', handler)
    }
  })

  it('keeps File objects as objects in the captured submit context', function() {
    this.server.respondWith('POST', '/upload', 'uploaded')
    var form = make(
      '<form hx-post="/upload" hx-submit-context="true" hx-encoding="multipart/form-data">' +
      '  <input type="file" name="attachment">' +
      '  <button type="submit" name="action" value="upload">Upload</button>' +
      '</form>')
    var input = form.querySelector('input[type="file"]')
    var file = new File(['hello'], 'hello.txt', { type: 'text/plain' })
    var dataTransfer = new DataTransfer()
    dataTransfer.items.add(file)
    input.files = dataTransfer.files

    var seen = null
    var configHandler = htmx.on('htmx:configRequest', function(evt) {
      seen = evt.detail.unfilteredFormData.get('attachment')
    })
    var pending = []
    var handler = collectConfirmations(pending)
    try {
      form.querySelector('button[value="upload"]').click()
      pending.length.should.equal(1)

      // clear the file input while the confirmation is pending
      input.files = new DataTransfer().files

      pending[0].issueRequest(true)
      this.server.respond()

      this.server.requests.length.should.equal(1)
      // the snapshot kept the File as an object rather than serializing or losing it
      seen.should.be.an.instanceof(File)
      seen.name.should.equal('hello.txt')
    } finally {
      htmx.off('htmx:confirm', handler)
      htmx.off('htmx:configRequest', configHandler)
    }
  })

  it('leaves no resumable request when native validation fails', function() {
    this.server.respondWith('POST', '/save', 'saved')
    var form = make(
      '<form hx-post="/save" hx-submit-context="true" novalidate hx-validate="true">' +
      '  <input type="text" name="memo" required>' +
      '  <button type="submit" name="action" value="save">Save Draft</button>' +
      '</form>')
    var pending = []
    var handler = collectConfirmations(pending)
    var halted = 0
    var haltedHandler = htmx.on('htmx:validation:halted', function() {
      halted++
    })
    try {
      var saveBtn = form.querySelector('button[value="save"]')

      // invalid submission: halted before confirmation, nothing resumable is left behind
      saveBtn.click()
      halted.should.equal(1)
      pending.length.should.equal(0)
      this.server.respond()
      this.server.requests.length.should.equal(0)

      // fixing the input and retrying confirms and sends normally
      form.querySelector('input[name="memo"]').value = 'now valid'
      saveBtn.click()
      pending.length.should.equal(1)
      pending[0].issueRequest(true)
      this.server.respond()
      this.server.requests.length.should.equal(1)
      getParameters(this.server.requests[0]).should.deep.equal({ memo: 'now valid', action: 'save' })
    } finally {
      htmx.off('htmx:confirm', handler)
      htmx.off('htmx:validation:halted', haltedHandler)
    }
  })

  it('keeps the original value timing when hx-submit-context is not set', function() {
    this.server.respondWith('POST', '/save', 'saved')
    this.server.respondWith('POST', '/publish', 'published')
    var form = make(
      '<form hx-post="/default" hx-swap="none">' +
      '  <input type="text" name="memo" value="initial">' +
      '  <button type="submit" name="action" value="save" formaction="/save">Save Draft</button>' +
      '  <button type="submit" name="action" value="publish" formaction="/publish">Publish</button>' +
      '</form>')
    var pending = []
    var handler = collectConfirmations(pending)
    try {
      form.querySelector('button[value="save"]').click()
      form.querySelector('button[value="publish"]').click()
      pending.length.should.equal(2)

      // without the opt-in, both resumed confirmations read the current lastButtonClicked
      pending[1].issueRequest(true)
      this.server.respond()
      pending[0].issueRequest(true)
      this.server.respond()

      this.server.requests.length.should.equal(2)
      this.server.requests[0].url.should.equal('/publish')
      getParameters(this.server.requests[0]).should.deep.equal({ memo: 'initial', action: 'publish' })
      this.server.requests[1].url.should.equal('/publish')
      getParameters(this.server.requests[1]).should.deep.equal({ memo: 'initial', action: 'publish' })
    } finally {
      htmx.off('htmx:confirm', handler)
    }
  })
})
