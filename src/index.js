import { observe } from './observe.js'
import { computed } from './computed.js'
import { dispose } from './dispose.js'
import { process } from './batcher.js'
import { transaction } from './reactive.js'

const api = {
  observe,
  computed,
  dispose,
  batch: process,
  transaction
}

export default api

export { observe, computed, dispose, process as batch, transaction }
