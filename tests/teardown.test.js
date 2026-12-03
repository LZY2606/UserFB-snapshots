import { app, text } from "../index.js"
import { t, equal, deepEqual } from "twist"

// Controlled requestAnimationFrame: callbacks are queued manually so tests
// decide exactly when (or if) a scheduled render runs.
var rafQueue = []
var nextRafId = 0
var cancelled = []

globalThis.requestAnimationFrame = (cb) => (
  rafQueue.push([++nextRafId, cb]), nextRafId
)
globalThis.cancelAnimationFrame = (id) => {
  cancelled.push(id)
  var i = rafQueue.findIndex(([rid]) => rid === id)
  if (i !== -1) rafQueue.splice(i, 1)
}

var flushRaf = () => rafQueue.splice(0).map(([, cb]) => cb())

var resetRaf = () => {
  rafQueue = []
  cancelled = []
}

// A minimal stand-in for a mount node. Render never runs in these tests, so
// recycling it is all that happens.
var fakeNode = () => ({ nodeType: 1, nodeName: "MAIN", childNodes: [] })

// A recording subscriber: logs start/stop of every subscription instance.
var recorder = (log) => (dispatch, props) => (
  log.push("start" + props.n), () => log.push("stop" + props.n)
)

export default [
  t("app teardown", [
    t("returns dispatch exposing an idempotent teardown", [
      equal(
        typeof app({ init: 0 }).teardown,
        "function"
      ),
      (() => {
        var log = []
        var dispatch = app({
          init: 0,
          subscriptions: (state) => [[recorder(log), { n: state }]],
        })
        dispatch.teardown()
        dispatch.teardown()
        return deepEqual(log, ["start0", "stop0"])
      })(),
    ]),

    t("cancels a render that was scheduled but never started", [
      (() => {
        resetRaf()
        var viewCalls = []
        var dispatch = app({
          node: fakeNode(),
          view: (state) => (viewCalls.push(state), text("x")),
          init: 0,
        })
        dispatch((s) => s + 1)
        dispatch.teardown()
        dispatch((s) => s + 1)
        flushRaf()
        return deepEqual(
          [viewCalls, cancelled.length, rafQueue.length],
          [[], 1, 0]
        )
      })(),
    ]),

    t("runs effect cleanups in registration order", [
      (() => {
        var log = []
        var fx = (name) => () => (
          log.push("run" + name), () => log.push("clean" + name)
        )
        var dispatch = app({ init: [0, fx("A"), fx("B")] })
        dispatch((s) => [s, fx("C")])
        dispatch.teardown()
        return deepEqual(log, ["runA", "runB", "runC", "cleanA", "cleanB", "cleanC"])
      })(),
    ]),

    t("never merges two independent effects with equal payloads", [
      (() => {
        var runs = 0
        var cleans = 0
        var fx = (dispatch, payload) => (runs++, () => cleans++)
        var dispatch = app({ init: [0, [fx, "same"], [fx, "same"]] })
        dispatch.teardown()
        return deepEqual([runs, cleans], [2, 2])
      })(),
    ]),

    t("releases effects before subscriptions, each exactly once", [
      (() => {
        var log = []
        var dispatch = app({
          init: [0, () => () => log.push("cleanFx")],
          subscriptions: (state) => [[recorder(log), { n: state }]],
        })
        dispatch((s) => s + 1)
        dispatch((s) => s + 1)
        dispatch.teardown()
        return deepEqual(log, [
          "start0",
          "stop0",
          "start1",
          "stop1",
          "start2",
          "cleanFx",
          "stop2",
        ])
      })(),
    ]),

    t("a throwing cleanup neither stops the others nor hides the error", [
      (() => {
        var log = []
        var errors = []
        var boom = Error("boom")
        var dispatch = app({
          init: [
            0,
            () => () => {
              log.push("cleanA")
              throw boom
            },
            () => () => log.push("cleanB"),
          ],
          subscriptions: (state) => [[recorder(log), { n: state }]],
          onError: (error) => errors.push(error),
        })
        dispatch.teardown()
        return deepEqual(
          [log, errors],
          [["start0", "cleanA", "cleanB", "stop0"], [boom]]
        )
      })(),
    ]),

    t("default onError rethrows only after every cleanup ran", [
      (() => {
        var log = []
        var dispatch = app({
          init: [
            0,
            () => () => {
              log.push("cleanA")
              throw Error("boom")
            },
            () => () => log.push("cleanB"),
          ],
        })
        var thrown
        try {
          dispatch.teardown()
        } catch (error) {
          thrown = error.message
        }
        return deepEqual([log, thrown], [["cleanA", "cleanB"], "boom"])
      })(),
    ]),

    t("dispatching a null state terminates the app but keeps cleanups", [
      (() => {
        var log = []
        var dispatch = app({
          init: [0, () => () => log.push("cleanFx")],
          subscriptions: (state) => [[recorder(log), { n: state }]],
        })
        dispatch(() => null)
        dispatch((s) => s + 1)
        dispatch.teardown()
        return deepEqual(log, ["start0", "cleanFx", "stop0"])
      })(),
    ]),

    t("stale dispatch handles stay inert after teardown", [
      (() => {
        resetRaf()
        var log = []
        var saved
        var viewCalls = []
        var dispatch = app({
          node: fakeNode(),
          view: (state) => (viewCalls.push(state), text("x")),
          init: [0, (d) => ((saved = d), () => log.push("cleanFx"))],
          subscriptions: (state) => [[recorder(log), { n: state }]],
        })
        dispatch.teardown()
        // The dispatch held by the host page and the one captured inside a
        // deferred effect must both be powerless now.
        saved((s) => s + 1)
        saved([42, () => log.push("runLateFx")])
        dispatch((s) => s + 1)
        flushRaf()
        return deepEqual(
          [log, viewCalls, cancelled.length, rafQueue.length],
          [["start0", "cleanFx", "stop0"], [], 1, 0]
        )
      })(),
    ]),

    t("tears down a view-less, subscription-less app without fuss", [
      (() => {
        var dispatch = app({ init: 1 })
        dispatch.teardown()
        dispatch.teardown()
        return equal(rafQueue.length, 0)
      })(),
    ]),
  ]),
]
