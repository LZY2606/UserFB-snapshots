// 宿主 <-> 扩展 Worker 之间的消息类型约定。
// 所有受控资源请求都携带 extension 自己的 generation，宿主据此做代次校验。
export const MSG = {
  // host -> worker
  INIT: 'init',
  CALL: 'call',
  RELEASE_BLOCK: 'release',
  EXPORT_STATE: 'exportState',
  MIGRATE: 'migrate',
  RESOURCE_RESPONSE: 'res:response',
  TIMER_FIRED: 'res:timerFired',
  EVENT_DELIVERY: 'res:event',
  COMMAND_INVOKE: 'res:command',
  SHUTDOWN: 'shutdown',

  // worker -> host
  READY: 'ready',
  CALL_RESULT: 'callResult',
  STATE_EXPORT: 'stateExport',
  MIGRATE_RESULT: 'migrateResult',
  RESOURCE_REQUEST: 'res:request',
  COMMAND_RESULT: 'res:commandResult',
  LOG: 'log'
};

// 三类受控资源的请求种类
export const RES = {
  TIMER_SET: 'timer.set',
  TIMER_CLEAR: 'timer.clear',
  EVENTS_ON: 'events.on',
  EVENTS_OFF: 'events.off',
  COMMAND_REGISTER: 'command.register',
  COMMAND_UNREGISTER: 'command.unregister'
};
