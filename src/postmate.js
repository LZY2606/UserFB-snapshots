
/**
 * The type of messages our frames our sending
 * @type {String}
 */
export const messageType = 'application/x-postmate-v1+json'

/**
 * The maximum number of attempts to send a handshake request to the parent
 * @type {Number}
 */
export const maxHandshakeRequests = 5

/**
 * Error codes exposed on rejected promises / thrown errors so callers can tell
 * a temporarily unready connection apart from a replaced session or a
 * destroyed instance.
 * @type {String}
 */
export const errorCodes = {
  REPLACED: 'POSTMATE_SESSION_REPLACED',
  NOT_READY: 'POSTMATE_NOT_READY',
  DESTROYED: 'POSTMATE_DESTROYED',
}

/**
 * Builds an Error carrying one of the public Postmate error codes.
 * @param  {String} message Human readable message
 * @param  {String} code    Machine readable code
 * @return {Error}
 */
const postmateError = (message, code) => {
  const error = new Error(message)
  error.code = code
  return error
}

/**
 * A unique message ID that is used to ensure responses are sent to the correct requests
 * @type {Number}
 */
let _messageId = 0

/**
 * Increments and returns a message ID
 * @return {Number} A unique ID for a message
 */
export const generateNewMessageId = () => ++_messageId

/**
 * Postmate logging function that enables/disables via config
 * @param  {Object} ...args Rest Arguments
 */
export const log = (...args) => Postmate.debug ? console.log(...args) : null // eslint-disable-line no-console

/**
 * Takes a URL and returns the origin
 * @param  {String} url The full URL being requested
 * @return {String}     The URLs origin
 */
export const resolveOrigin = (url) => {
  const a = document.createElement('a')
  a.href = url
  const protocol = a.protocol.length > 4 ? a.protocol : window.location.protocol
  const host = a.host.length ? ((a.port === '80' || a.port === '443') ? a.hostname : a.host) : window.location.host
  return a.origin || `${protocol}//${host}`
}

const messageTypes = {
  handshake: 1,
  'handshake-reply': 1,
  call: 1,
  emit: 1,
  reply: 1,
  request: 1,
}

/**
 * Ensures that a message is safe to interpret
 * @param  {Object} message The postmate message being sent
 * @param  {String|Boolean} allowedOrigin The whitelisted origin or false to skip origin check
 * @return {Boolean}
 */
export const sanitize = (message, allowedOrigin) => {
  if (
    typeof allowedOrigin === 'string' &&
    message.origin !== allowedOrigin
  ) return false
  if (!message.data) return false
  if (
    typeof message.data === 'object' &&
    !('postmate' in message.data)
  ) return false
  if (message.data.type !== messageType) return false
  if (!messageTypes[message.data.postmate]) return false
  return true
}

/**
 * Takes a model, and searches for a value by the property
 * @param  {Object} model     The dictionary to search against
 * @param  {String} property  A path within a dictionary (i.e. 'window.location.href')
 * @param  {Object} data      Additional information from the get request that is
 *                            passed to functions in the child model
 * @return {Promise}
 */
export const resolveValue = (model, property) => {
  const unwrappedContext = typeof model[property] === 'function'
    ? model[property]() : model[property]
  return Postmate.Promise.resolve(unwrappedContext)
}

/**
 * Composes an API to be used by the parent.
 *
 * A single ParentAPI instance is created for a Postmate instance and is kept
 * alive across iframe navigations. Each method validates against the session
 * that is current at call time, so a ParentAPI handed to application code
 * continues to work after the frame reloads.
 *
 * @param {Object} info Information on the consumer
 */
export class ParentAPI {
  constructor (info) {
    this.postmate = info.postmate || info
    this.parent = this.postmate.parent
    this.frame = this.postmate.frame
    this.child = this.postmate.child
    this.childOrigin = this.postmate.childOrigin

    this.events = {}

    if (process.env.NODE_ENV !== 'production') {
      log('Parent: Registering API')
      log('Parent: Awaiting messages...')
    }

    this.listener = (e) => {
      if (this.postmate.destroyed) return false
      if (!sanitize(e, this.postmate.childOrigin)) return false
      // The WindowProxy is shared across navigations, the source identity still
      // stops same-origin siblings from injecting messages.
      if (e.source !== this.postmate.child) return false

      const session = this.postmate.session
      if (!session || !session.ready || session.closed) return false
      // Session identity is what separates the previous document from the new
      // one even when the WindowProxy object is unchanged.
      if (e.data.session !== session.id) return false

      /**
       * the assignments below ensures that e, data, and value are all defined
       */
      const { data, name } = (((e || {}).data || {}).value || {})

      if (e.data.postmate === 'emit') {
        if (process.env.NODE_ENV !== 'production') {
          log(`Parent: Received event emission: ${name}`)
        }
        if (name in this.events) {
          this.events[name].forEach(callback => {
            callback.call(this, data)
          })
        }
      }
    }

    this.parent.addEventListener('message', this.listener, false)
    if (process.env.NODE_ENV !== 'production') {
      log('Parent: Awaiting event emissions from Child')
    }
  }

  get (property) {
    const postmate = this.postmate

    if (postmate.destroyed) {
      return Postmate.Promise.reject(postmateError('Postmate instance was destroyed', errorCodes.DESTROYED))
    }

    const session = postmate.session
    if (!session || !session.ready || session.closed) {
      // Do not queue the request: an operation issued while the new document
      // is still handshaking must fail now instead of running later.
      return Postmate.Promise.reject(postmateError('Postmate connection is not ready', errorCodes.NOT_READY))
    }

    return new Postmate.Promise((resolve, reject) => {
      // Extract data from response and kill listeners
      const uid = generateNewMessageId()
      let settled = false
      const entry = { uid, session, listener: null, reject: null }

      const cleanup = () => {
        postmate.pendingGets.delete(entry)
        this.parent.removeEventListener('message', transact, false)
      }

      const settle = (handler, value) => {
        if (settled) return
        settled = true
        cleanup()
        handler(value)
      }

      const transact = (e) => {
        if (!sanitize(e, postmate.childOrigin)) return
        if (e.source !== postmate.child) return
        if (e.data.postmate !== 'reply') return
        if (e.data.session !== session.id) return
        if (e.data.uid !== uid) return
        settle(resolve, e.data.value)
      }

      entry.listener = transact
      entry.reject = (error) => settle(reject, error)
      postmate.pendingGets.add(entry)

      // Prepare for response from Child...
      this.parent.addEventListener('message', transact, false)

      // Then ask child for information
      postmate.child.postMessage({
        postmate: 'request',
        type: messageType,
        session: session.id,
        property,
        uid,
      }, postmate.childOrigin)
    })
  }

  call (property, data) {
    const postmate = this.postmate

    if (postmate.destroyed) {
      throw postmateError('Postmate instance was destroyed', errorCodes.DESTROYED)
    }

    const session = postmate.session
    if (!session || !session.ready || session.closed) {
      // Never queue a call for the next document.
      throw postmateError('Postmate connection is not ready', errorCodes.NOT_READY)
    }

    // Send information to the child
    postmate.child.postMessage({
      postmate: 'call',
      type: messageType,
      session: session.id,
      property,
      data,
    }, postmate.childOrigin)
  }

  on (eventName, callback) {
    if (!this.events[eventName]) {
      this.events[eventName] = []
    }
    this.events[eventName].push(callback)
  }

  destroy () {
    const postmate = this.postmate

    // Idempotent: a second destroy must be a no-op.
    if (postmate.destroyed) return

    if (process.env.NODE_ENV !== 'production') {
      log('Parent: Destroying Postmate instance')
    }

    postmate.destroyed = true
    postmate.invalidate(errorCodes.DESTROYED)
    postmate.removeLoadListener()

    // If the instance is destroyed before its first handshake settled, the
    // initial promise must not hang forever.
    if (!postmate._initialSettled) {
      postmate._initialSettled = true
      postmate.rejectInitial(postmateError('Postmate instance was destroyed', errorCodes.DESTROYED))
    }

    this.parent.removeEventListener('message', this.listener, false)
    this.events = {}

    if (postmate.frame.parentNode) {
      postmate.frame.parentNode.removeChild(postmate.frame)
    }
  }
}

/**
 * Composes an API to be used by the child.
 *
 * The ChildAPI object is bound to the session that created it. If the same
 * document ever observes a newer session, the old API can no longer emit.
 *
 * @param {Object} info Information on the consumer
 */
export class ChildAPI {
  constructor (info) {
    this.model = info.model
    this.parent = info.parent
    this.parentOrigin = info.parentOrigin
    this.child = info.child
    this.sessionId = info.sessionId
    this.state = info.state

    if (process.env.NODE_ENV !== 'production') {
      log('Child: Registering API')
      log('Child: Awaiting messages...')
    }
  }

  emit (name, data) {
    if (this.state.destroyed) return
    // The document may have moved on to another session; an emit from the
    // previous session must not be attributed to the new one.
    if (!this.state.established || this.state.sessionId !== this.sessionId) return

    if (process.env.NODE_ENV !== 'production') {
      log(`Child: Emitting Event "${name}"`, data)
    }
    this.parent.postMessage({
      postmate: 'emit',
      type: messageType,
      session: this.sessionId,
      value: {
        name,
        data,
      },
    }, this.parentOrigin)
  }
}

/**
  * The entry point of the Parent.
  * @type {Class}
 */
class Postmate {
  static debug = false // eslint-disable-line no-undef

  // Internet Explorer craps itself
  static Promise = (() => {
    try {
      return window ? window.Promise : Promise
    } catch (e) {
      return null
    }
  })()

  /**
   * Sets options related to the Parent
   * @param {Object} object The element to inject the frame into, and the url
   * @return {Promise}
   */
  constructor ({
    container = typeof container !== 'undefined' ? container : document.body, // eslint-disable-line no-use-before-define
    model,
    url,
    name,
    classListArray = [],
  }) { // eslint-disable-line no-undef
    this.parent = window
    this.frame = document.createElement('iframe')
    this.frame.name = name || ''
    this.frame.classList.add.apply(this.frame.classList, classListArray)
    container.appendChild(this.frame)
    this.child = this.frame.contentWindow || this.frame.contentDocument.parentWindow
    this.model = model || {}

    // The connection is permanently bound to the origin of the original URL.
    this.childOrigin = resolveOrigin(url)
    this.sessionGeneration = 0
    this.session = null
    this.pendingGets = new Set()
    this.destroyed = false
    this.handshakeReplyListener = null
    this.handshakeTimer = null
    this.loadListener = null

    this.api = new ParentAPI({ postmate: this })
    this._initialSettled = false
    this.ready = new Postmate.Promise((resolve, reject) => {
      this.resolveInitial = resolve
      this.rejectInitial = reject
    })

    this.loadListener = () => this.handleLoad()
    if (this.frame.attachEvent) {
      this.frame.attachEvent('onload', this.loadListener)
    } else {
      this.frame.addEventListener('load', this.loadListener, false)
    }

    if (process.env.NODE_ENV !== 'production') {
      log('Parent: Loading frame', { url })
    }
    this.frame.src = url

    return this.ready
  }

  /**
   * The iframe load event is the session boundary. The previous document
   * session is invalidated synchronously, then a fresh handshake round starts
   * with a new generation number.
   */
  handleLoad () {
    if (this.destroyed) return

    this.invalidate(errorCodes.REPLACED)
    const generation = ++this.sessionGeneration
    const session = {
      id: generation,
      ready: false,
      closed: false,
    }
    this.session = session
    this.child = this.frame.contentWindow || this.child
    this.api.child = this.child

    const reply = (e) => {
      if (this.destroyed) return
      if (!sanitize(e, this.childOrigin)) return
      if (e.source !== this.child) return
      if (e.data.postmate !== 'handshake-reply') return
      // A reply from an older round must not revive the connection.
      if (e.data.session !== session.id) return
      if (this.session !== session || session.closed) return

      session.ready = true
      this.clearHandshakeRound()

      if (process.env.NODE_ENV !== 'production') {
        log('Parent: Received handshake reply from Child')
        log('Parent: Saving Child origin', this.childOrigin)
      }

      if (!this._initialSettled) {
        this._initialSettled = true
        this.resolveInitial(this.api)
      }
    }

    this.handshakeReplyListener = reply
    this.parent.addEventListener('message', reply, false)

    let attempt = 0
    const send = () => {
      // A later load has already replaced this round.
      if (this.destroyed || this.session !== session || session.closed) return

      attempt++
      // Retries in the same round reuse this generation number.
      if (process.env.NODE_ENV !== 'production') {
        log(`Parent: Sending handshake attempt ${attempt}`, { childOrigin: this.childOrigin, session: session.id })
      }
      this.child.postMessage({
        postmate: 'handshake',
        type: messageType,
        session: session.id,
        model: this.model,
      }, this.childOrigin)

      if (attempt === maxHandshakeRequests) {
        this.clearHandshakeRound()
      }
    }

    send()
    if (attempt < maxHandshakeRequests) {
      this.handshakeTimer = setInterval(send, 500)
    }
  }

  /**
   * Synchronously closes the current session and rejects every get that is
   * still waiting for a reply from that session.
   * @param {String} code Error code used for the rejected gets
   */
  invalidate (code) {
    if (this.session) {
      this.session.closed = true
    }
    this.clearHandshakeRound()

    const entries = [...this.pendingGets]
    for (const entry of entries) {
      if (process.env.NODE_ENV !== 'production') {
        log('Parent: Rejecting in-flight get because the session ended')
      }
      entry.reject(postmateError(`Postmate get failed: ${code}`, code))
    }
  }

  /**
   * Removes the listener and interval belonging to the current handshake
   * round. Retries from a round that has ended cannot send anything else.
   */
  clearHandshakeRound () {
    if (this.handshakeReplyListener) {
      this.parent.removeEventListener('message', this.handshakeReplyListener, false)
      this.handshakeReplyListener = null
    }
    if (this.handshakeTimer != null) {
      clearInterval(this.handshakeTimer)
      this.handshakeTimer = null
    }
  }

  /**
   * Removes this instance's load listener.
   */
  removeLoadListener () {
    if (!this.loadListener) return
    if (this.frame.detachEvent) {
      this.frame.detachEvent('onload', this.loadListener)
    } else {
      this.frame.removeEventListener('load', this.loadListener, false)
    }
    this.loadListener = null
  }
}

/**
 * The entry point of the Child
 * @type {Class}
 */
Postmate.Model = class Model {
  /**
   * Initializes the child, model, parent, and responds to the Parents handshake
   * @param {Object} model Hash of values, functions, or promises
   * @return {Promise}       The Promise that resolves when the handshake has been received
   */
  constructor (model) {
    this.child = window
    this.model = model
    this.parent = this.child.parent
    this.sessionId = null
    this.parentOrigin = null
    this.established = false
    this.destroyed = false
    this.requestListener = null
    this.messageListener = null
    this._initialSettled = false
    return this.sendHandshakeReply()
  }

  /**
   * Responds to a handshake initiated by the Parent.
   *
   * The listener stays installed so that a repeated handshake from the same
   * round can be answered, but repeated handshakes never merge the model or
   * install another request listener.
   *
   * @return {Promise} Resolves an object that exposes an API for the Child
   */
  sendHandshakeReply () {
    return new Postmate.Promise((resolve, reject) => {
      const shake = (e) => {
        if (this.destroyed) return
        if (!sanitize(e, this.parentOrigin || false)) return
        if (e.data.postmate !== 'handshake') return
        // Only the actual parent window may handshake with this document.
        if (e.source !== this.parent) return
        if (typeof e.data.session !== 'number') return

        const sessionId = e.data.session

        if (!this.established) {
          this.establish(sessionId, e.origin, e.data.model, resolve)
          this.replyToHandshake(e, sessionId)
          return
        }

        if (sessionId === this.sessionId) {
          // Same round: reply only, never re-merge or re-install listeners.
          this.replyToHandshake(e, sessionId)
          return
        }

        if (sessionId > this.sessionId) {
          // A newer document session supersedes this one.
          this.establish(sessionId, e.origin, e.data.model, resolve)
          this.replyToHandshake(e, sessionId)
          return
        }

        if (process.env.NODE_ENV !== 'production') {
          log('Child: Ignoring handshake from an older session')
        }
      }

      this.messageListener = shake
      this.child.addEventListener('message', shake, false)
    })
  }

  /**
   * Activates a session in the child document. Any still running model
   * function from a previous session is left alone; its eventual result is
   * discarded by the request handler because the session changed.
   *
   * @param {Number} sessionId Session generation supplied by the parent
   * @param {String} origin    Parent origin
   * @param {Object} defaults  Model defaults supplied by the parent
   * @param {Function} resolve Resolver for the initial handshake promise
   */
  establish (sessionId, origin, defaults, resolve) {
    if (process.env.NODE_ENV !== 'production') {
      log('Child: Received handshake from Parent')
    }

    this.sessionId = sessionId
    this.parentOrigin = origin
    this.established = true

    // Extend model with the one provided by the parent, preserving the
    // historical merge order: parent defaults overwrite child values.
    if (defaults) {
      Object.keys(defaults).forEach(key => {
        this.model[key] = defaults[key]
      })
      if (process.env.NODE_ENV !== 'production') {
        log('Child: Inherited and extended model from Parent')
      }
    }

    if (process.env.NODE_ENV !== 'production') {
      log('Child: Saving Parent origin', this.parentOrigin)
    }

    if (!this.requestListener) {
      this.requestListener = this.createRequestListener()
      this.child.addEventListener('message', this.requestListener, false)
    }

    const api = new ChildAPI({
      model: this.model,
      parent: this.parent,
      parentOrigin: this.parentOrigin,
      child: this.child,
      sessionId,
      state: this,
    })
    this.api = api

    if (!this._initialSettled) {
      this._initialSettled = true
      resolve(api)
    }
  }

  /**
   * Sends a handshake reply to the exact window/origin/session that asked.
   * @param {Object} e         Incoming handshake event
   * @param {Number} sessionId Session generation
   */
  replyToHandshake (e, sessionId) {
    if (process.env.NODE_ENV !== 'production') {
      log('Child: Sending handshake reply to Parent')
    }
    e.source.postMessage({
      postmate: 'handshake-reply',
      type: messageType,
      session: sessionId,
    }, e.origin)
  }

  /**
   * Creates the persistent listener that serves get and call messages.
   *
   * Every request is checked against the parent window, parent origin and the
   * session that is current when it arrives. An asynchronous model result is
   * only sent back when its originating session is still current.
   *
   * @return {Function}
   */
  createRequestListener () {
    return (e) => {
      if (this.destroyed) return
      if (!sanitize(e, this.parentOrigin)) return
      if (e.source !== this.parent) return
      if (!this.established) return
      if (e.data.session !== this.sessionId) return

      if (process.env.NODE_ENV !== 'production') {
        log('Child: Received request', e.data)
      }

      const { property, uid, data } = e.data

      if (e.data.postmate === 'call') {
        // The session was checked above, so this call belongs to the current
        // document and may run.
        if (property in this.model && typeof this.model[property] === 'function') {
          this.model[property](data)
        }
        return
      }

      if (e.data.postmate !== 'request') return

      const requestSession = this.sessionId
      const replySource = e.source
      const replyOrigin = e.origin

      // Reply to Parent, but only if the session that accepted this request
      // is still the current session when the value settles.
      resolveValue(this.model, property)
        .then(value => {
          if (this.destroyed) return
          if (!this.established) return
          if (this.sessionId !== requestSession) return
          if (replySource !== this.parent) return
          replySource.postMessage({
            property,
            postmate: 'reply',
            type: messageType,
            session: requestSession,
            uid,
            value,
          }, replyOrigin)
        })
    }
  }
}

export { Postmate }
