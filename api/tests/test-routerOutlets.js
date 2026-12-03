"use strict"

// Tests for named outlets: one navigation prepares a whole group of outlet
// components (some of them behind manually controlled promises) and only
// commits them together.
var o = require("ospec")
var browserMock = require("../../test-utils/browserMock")
var throttleMocker = require("../../test-utils/throttleMock")

var m = require("../../render/hyperscript")
var coreRenderer = require("../../render/render")
var apiMountRedraw = require("../../api/mount-redraw")
var apiRouter = require("../../api/router")

function deferred() {
	var resolve, reject
	var promise = new Promise(function(res, rej) {
		resolve = res
		reject = rej
	})
	return {promise: promise, resolve: resolve, reject: reject}
}

function waitTicks(n) {
	n = Math.max(n, 1)
	return new Promise(function(resolve) {
		return loop()
		function loop() {
			if (n === 0) resolve()
			else { n--; setTimeout(loop, 4) }
		}
	})
}

// A component rendering a recognizable tag/text and recording lifecycle.
function taggedComponent(tag, text, hooks) {
	hooks = hooks || {}
	return {
		oncreate: hooks.oncreate || function() {},
		onremove: hooks.onremove || function() {},
		view: function(vnode) {
			var suffix = vnode.attrs && vnode.attrs.id != null ? ":" + vnode.attrs.id : ""
			return m(tag, text + suffix)
		},
	}
}

function textOf(root) {
	return root.firstChild == null ? null :
		root.firstChild.firstChild && root.firstChild.firstChild.nodeValue
}

o.spec("named outlets", function() {
	var $window, mainRoot, sideRoot, mountRedraw, route, throttleMock
	var realError

	o.beforeEach(function() {
		$window = browserMock({protocol: "http:", hostname: "localhost"})
		$window.setTimeout = setTimeout
		throttleMock = throttleMocker()

		mainRoot = $window.document.createElement("main")
		sideRoot = $window.document.createElement("aside")
		$window.document.body.appendChild(mainRoot)
		$window.document.body.appendChild(sideRoot)

		mountRedraw = apiMountRedraw(coreRenderer($window), throttleMock.schedule, console)
		route = apiRouter($window, mountRedraw)
		route.prefix = "#!"
		realError = console.error
	})

	o.afterEach(function() {
		o(throttleMock.queueLength()).equals(0)
		console.error = realError
	})

	function start(routes) {
		$window.location.href = "#!/"
		// Legacy single-root form first...
		route(mainRoot, "/", routes)
		// ...named-outlet form for the auxiliary panel.
		route({name: "aside", dom: sideRoot}, "/", routes)
	}

	o("renders one group into two roots from a single navigation", function() {
		var main = taggedComponent("h1", "main-a")
		var side = taggedComponent("nav", "side-a")

		start({
			"/": {default: main, aside: side},
		})

		o(textOf(mainRoot)).equals("main-a")
		o(textOf(sideRoot)).equals("side-a")
		o(route.get()).equals("/")
	})

	o("passes the same route params to every outlet", function() {
		var main = taggedComponent("h1", "main")
		var side = taggedComponent("nav", "side")

		$window.location.href = "#!/thing/42"
		route(mainRoot, "/thing/:id", {"/thing/:id": {default: main, aside: side}})
		route({name: "aside", dom: sideRoot}, "/thing/:id",
			{"/thing/:id": {default: main, aside: side}})

		o(textOf(mainRoot)).equals("main:42")
		o(textOf(sideRoot)).equals("side:42")
		o(route.param("id")).equals("42")
		o(route.param()).deepEquals({id: "42"})
	})

	o("commits both outlets together only after every async outlet settles", function() {
		var d1 = deferred(), d2 = deferred()
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainBCreate = o.spy()
		var sideBCreate = o.spy()
		var mainB = taggedComponent("h2", "main-b", {oncreate: mainBCreate})
		var sideB = taggedComponent("nav", "side-b", {oncreate: sideBCreate})

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {
				default: {onmatch: function() { return d1.promise }},
				aside: {onmatch: function() { return d2.promise }},
			},
		})

		route.set("/b")

		return waitTicks(1).then(function() {
			// Preparation in flight: the old group stays visible everywhere.
			o(textOf(mainRoot)).equals("main-a")
			o(textOf(sideRoot)).equals("side-a")
			o(route.get()).equals("/")

			d1.resolve(mainB)
			return waitTicks(1)
		}).then(function() {
			// One outlet is ready, but the panel is still pending: no swap.
			o(textOf(mainRoot)).equals("main-a")
			o(textOf(sideRoot)).equals("side-a")
			o(mainBCreate.callCount).equals(0)
			o(sideBCreate.callCount).equals(0)

			d2.resolve(sideB)
			return waitTicks(1)
		}).then(function() {
			// Both ready: the whole group commits in one step.
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-b")
			o(textOf(sideRoot)).equals("side-b")
			o(mainBCreate.callCount).equals(1)
			o(sideBCreate.callCount).equals(1)
			o(route.get()).equals("/b")
		})
	})

	o("outlet settlement order does not matter", function() {
		var d1 = deferred(), d2 = deferred()
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainB = taggedComponent("h2", "main-b")
		var sideB = taggedComponent("nav", "side-b")

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {
				default: {onmatch: function() { return d1.promise }},
				aside: {onmatch: function() { return d2.promise }},
			},
		})

		route.set("/b")

		return waitTicks(1).then(function() {
			// The panel settles before the main content.
			d2.resolve(sideB)
			return waitTicks(1)
		}).then(function() {
			o(textOf(mainRoot)).equals("main-a")
			o(textOf(sideRoot)).equals("side-a")
			d1.resolve(mainB)
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-b")
			o(textOf(sideRoot)).equals("side-b")
		})
	})

	o("an outlet mounted mid-flight joins the pending navigation's commit", function() {
		var d = deferred()
		var mainA = taggedComponent("h1", "main-a")
		var mainB = taggedComponent("h2", "main-b")
		var sideB = taggedComponent("nav", "side-b")
		var routes = {
			"/": {default: mainA},
			"/b": {
				default: {onmatch: function() { return d.promise }},
				aside: sideB,
			},
		}

		$window.location.href = "#!/"
		route(mainRoot, "/", routes)
		o(textOf(mainRoot)).equals("main-a")

		route.set("/b")

		return waitTicks(1).then(function() {
			// Register the auxiliary panel while page B is still preparing.
			route({name: "aside", dom: sideRoot}, "/", routes)
			o(sideRoot.childNodes.length).equals(0)

			d.resolve(mainB)
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-b")
			o(textOf(sideRoot)).equals("side-b")
		})
	})

	o("an outlet can be re-registered onto a different DOM root", function() {
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")

		start({
			"/": {default: mainA, aside: sideA},
		})

		o(textOf(sideRoot)).equals("side-a")
		o(sideRoot.childNodes.length).equals(1)

		var replacement = $window.document.createElement("aside")
		route({name: "aside", dom: replacement}, "/", {
			"/": {default: mainA, aside: sideA},
		})

		// The old root was unmounted, the current generation renders anew.
		o(sideRoot.childNodes.length).equals(0)
		o(textOf(replacement)).equals("side-a")
	})

	o("keeps the old group when one outlet fails to resolve", function() {
		var d1 = deferred(), d2 = deferred()
		var failure = new Error("panel exploded")
		var errorSpy = console.error = o.spy()
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainBCreate = o.spy()
		var mainB = taggedComponent("h2", "main-b", {oncreate: mainBCreate})

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {
				default: {onmatch: function() { return d1.promise }},
				aside: {onmatch: function() { return d2.promise }},
			},
		})

		route.set("/b")

		return waitTicks(1).then(function() {
			d1.resolve(mainB)
			d2.reject(failure)
			return waitTicks(2)
		}).then(function() {
			throttleMock.fire()

			// Nothing from the failed generation is shown or instantiated.
			o(textOf(mainRoot)).equals("main-a")
			o(textOf(sideRoot)).equals("side-a")
			o(mainBCreate.callCount).equals(0)
			o(route.get()).equals("/")
			o(errorSpy.callCount).equals(1)
			o(errorSpy.args[0]).equals(failure)
		})
	})

	o("a late resolution from a superseded navigation creates no components", function() {
		var d1 = deferred(), d2 = deferred()
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainBCreate = o.spy()
		var sideBCreate = o.spy()
		var mainB = taggedComponent("h2", "main-b", {oncreate: mainBCreate})
		var sideB = taggedComponent("nav", "side-b", {oncreate: sideBCreate})
		var mainC = taggedComponent("h3", "main-c")
		var sideC = taggedComponent("nav", "side-c")

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {
				default: {onmatch: function() { return d1.promise }},
				aside: {onmatch: function() { return d2.promise }},
			},
			"/c": {default: mainC, aside: sideC},
		})

		route.set("/b")

		return waitTicks(1).then(function() {
			// A third page is requested while page B is still preparing.
			route.set("/c")
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-c")
			o(textOf(sideRoot)).equals("side-c")

			// The late results of the abandoned B navigation must be no-ops.
			d1.resolve(mainB)
			d2.resolve(sideB)
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(mainBCreate.callCount).equals(0)
			o(sideBCreate.callCount).equals(0)
			o(textOf(mainRoot)).equals("main-c")
			o(textOf(sideRoot)).equals("side-c")
			o(route.get()).equals("/c")
		})
	})

	o("a late rejection from a superseded navigation is swallowed", function() {
		var d1 = deferred(), d2 = deferred()
		var errorSpy = console.error = o.spy()
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainC = taggedComponent("h3", "main-c")
		var sideC = taggedComponent("nav", "side-c")

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {
				default: {onmatch: function() { return d1.promise }},
				aside: {onmatch: function() { return d2.promise }},
			},
			"/c": {default: mainC, aside: sideC},
		})

		route.set("/b")

		return waitTicks(1).then(function() {
			route.set("/c")
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			d1.reject(new Error("late"))
			d2.reject(new Error("later"))
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(errorSpy.callCount).equals(0)
			o(textOf(mainRoot)).equals("main-c")
			o(textOf(sideRoot)).equals("side-c")
		})
	})

	o("a redirect while preparing is handled as a brand-new full navigation", function() {
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainBCreate = o.spy()
		var mainB = taggedComponent("h2", "main-b", {oncreate: mainBCreate})
		var mainR = taggedComponent("h3", "main-r")
		var sideR = taggedComponent("nav", "side-r")
		var bMain = deferred(), bSide = deferred()

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {
				default: {onmatch: function() { route.set("/r"); return bMain.promise }},
				aside: {onmatch: function() { return bSide.promise }},
			},
			"/r": {default: mainR, aside: sideR},
		})

		route.set("/b")

		return waitTicks(2).then(function() {
			throttleMock.fire()

			// The redirected-to group committed as a whole; B never rendered.
			o(textOf(mainRoot)).equals("main-r")
			o(textOf(sideRoot)).equals("side-r")
			o(route.get()).equals("/r")

			// The abandoned B navigation settles late: it must stay a no-op.
			bMain.resolve(mainB)
			bSide.resolve(taggedComponent("nav", "side-b"))
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(mainBCreate.callCount).equals(0)
			o(textOf(mainRoot)).equals("main-r")
			o(textOf(sideRoot)).equals("side-r")
		})
	})

	o("browser back and forward drive both outlets through the same path", function() {
		var d = deferred()
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainB = taggedComponent("h2", "main-b")
		var sideB = taggedComponent("nav", "side-b")

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {
				default: {onmatch: function() { return d.promise }},
				aside: {view: function() { return m(sideB) }},
			},
		})

		route.set("/b")

		return waitTicks(1).then(function() {
			// Even with the main outlet pending, the aside keeps the old group.
			o(textOf(sideRoot)).equals("side-a")
			d.resolve(mainB)
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-b")
			o(textOf(sideRoot)).equals("side-b")

			$window.history.back()
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(route.get()).equals("/")
			o(textOf(mainRoot)).equals("main-a")
			o(textOf(sideRoot)).equals("side-a")

			$window.history.forward()
			return waitTicks(1)
		}).then(function() {
			throttleMock.fire()
			o(route.get()).equals("/b")
			o(textOf(mainRoot)).equals("main-b")
			o(textOf(sideRoot)).equals("side-b")
		})
	})

	o("route.SKIP from an outlet skips the whole group to the next route", function() {
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainC = taggedComponent("h3", "main-c")
		var sideC = taggedComponent("nav", "side-c")

		start({
			"/": {default: mainA, aside: sideA},
			// Both templates match the same path, so SKIP falls through.
			"/b": {
				default: {onmatch: function() { return route.SKIP }},
				aside: {view: function() { return m("div", "should not render") }},
			},
			"/:x": {default: mainC, aside: sideC},
		})

		route.set("/b")

		return waitTicks(2).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-c")
			o(textOf(sideRoot)).equals("side-c")
			o(route.get()).equals("/b")
		})
	})

	o("a route defining only one outlet leaves the other root untouched", function() {
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainB = taggedComponent("h2", "main-b")

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {default: mainB},
		})

		route.set("/b")

		return waitTicks(1).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-b")
			o(textOf(sideRoot)).equals("side-a")
		})
	})

	o("destroying one mount root leaves the other outlet navigable", function() {
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")
		var mainB = taggedComponent("h2", "main-b")
		var sideB = taggedComponent("nav", "side-b")
		var sideRemove = o.spy()
		sideA.onremove = sideRemove

		start({
			"/": {default: mainA, aside: sideA},
			"/b": {default: mainB, aside: sideB},
		})

		// Tear the auxiliary panel's mount root down.
		mountRedraw.mount(sideRoot, null)
		o(sideRemove.callCount).equals(1)
		o(sideRoot.childNodes.length).equals(0)

		route.set("/b")

		return waitTicks(1).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-b")
			o(sideRoot.childNodes.length).equals(0)

			// A new panel root can join the current generation later.
			var newSide = $window.document.createElement("aside")
			route({name: "aside", dom: newSide}, "/", {
				"/": {default: mainA, aside: sideA},
				"/b": {default: mainB, aside: sideB},
			})
			o(textOf(newSide)).equals("side-b")
			o(route.get()).equals("/b")
		})
	})

	o("destroying every mount root shuts the router down", function() {
		var mainA = taggedComponent("h1", "main-a")
		var sideA = taggedComponent("nav", "side-a")

		start({
			"/": {default: mainA, aside: sideA},
		})

		mountRedraw.mount(sideRoot, null)
		mountRedraw.mount(mainRoot, null)

		// Not ready anymore: navigation degrades to a full location change,
		// like the legacy single-root router after unmount.
		route.set("/b")
		o($window.location.hash).equals("#!/b")
	})

	o("a failure on the initial load falls back in every outlet", function() {
		var d = deferred()
		var failure = new Error("boot failure")
		console.error = o.spy()
		var fallbackMain = taggedComponent("h1", "fallback-main")
		var fallbackSide = taggedComponent("nav", "fallback-side")
		var routes = {
			"/": {default: fallbackMain, aside: fallbackSide},
			"/broken": {
				default: {onmatch: function() { return d.promise }},
				aside: {view: function() { return m("div") }},
			},
		}

		$window.location.href = "#!/broken"
		route(mainRoot, "/", routes)
		route({name: "aside", dom: sideRoot}, "/", routes)

		o(mainRoot.childNodes.length).equals(0)
		o(sideRoot.childNodes.length).equals(0)

		d.reject(failure)

		return waitTicks(2).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("fallback-main")
			o(textOf(sideRoot)).equals("fallback-side")
			o(route.get()).equals("/")
		})
	})

	o("legacy single-root usage still works alongside outlet maps", function() {
		var mainA = taggedComponent("h1", "main-a")
		var mainB = taggedComponent("h2", "main-b")

		$window.location.href = "#!/"
		route(mainRoot, "/", {
			"/": mainA,
			"/b": mainB,
		})

		o(textOf(mainRoot)).equals("main-a")
		route.set("/b")

		return waitTicks(1).then(function() {
			throttleMock.fire()
			o(textOf(mainRoot)).equals("main-b")
			o(route.get()).equals("/b")
		})
	})
})
