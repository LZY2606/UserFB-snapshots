"use strict"

/*
 * Regression program for layered (stacked) navigation in the Mithril-style
 * router.
 *
 * Run directly:   node api/tests/layered-navigation.cjs
 * Via harness:    node task_support/run.cjs
 *
 * The exported `run(check)` drives the REAL api/router, api/mount-redraw and
 * render/render stack together with the shared browser/DOM/history mocks.
 * `check(condition, message)` is the only assertion primitive; the harness in
 * task_support/run.cjs turns a failed check into a thrown error.
 */

var browserMock = require("../../test-utils/browserMock")
var throttleMock = require("../../test-utils/throttleMock")
var rendererFactory = require("../../render/render")
var mountRedraw = require("../../api/mount-redraw")
var routerFactory = require("../../api/router")
var h = require("../../render/hyperscript")

// Must match the reserved history-state key used by api/router.js.
var LAYER_STATE_KEY = "__mithrilRouteLayerChain__"

function createEnv() {
	var w = browserMock()
	w.setTimeout = setTimeout
	var clock = throttleMock()
	var errors = []
	var mr = mountRedraw(
		rendererFactory(),
		clock.schedule,
		{error: function(e) { errors.push(String(e && e.stack ? e.stack : e)) }}
	)
	var route = routerFactory(w, mr)
	route.prefix = ""

	// Count history API usage. The router itself also issues replaceState()
	// calls while persisting resolved chains, so callers snapshot counts.
	var history = w.history
	var origPush = history.pushState.bind(history)
	var origReplace = history.replaceState.bind(history)
	var origBack = history.back.bind(history)
	var origForward = history.forward.bind(history)
	var spy = {pushes: 0, replaces: 0, backs: 0, forwards: 0, pushUrls: [], replaceUrls: []}
	history.pushState = function(state, title, url) {
		spy.pushes++
		spy.pushUrls.push(url)
		return origPush(state, title, url)
	}
	history.replaceState = function(state, title, url) {
		spy.replaces++
		spy.replaceUrls.push(url)
		return origReplace(state, title, url)
	}
	history.back = function() { spy.backs++; return origBack() }
	history.forward = function() { spy.forwards++; return origForward() }

	return {w: w, clock: clock, mr: mr, route: route, errors: errors, spy: spy}
}

// Let the router's real setTimeout(resolveRoute) macrotask and the onmatch
// microtask chains settle, then flush the manual redraw scheduler.
async function settle(clock) {
	for (var round = 0; round < 4; round++) {
		await new Promise(function(resolve) { setTimeout(resolve, 6) })
		clock.fire()
		await Promise.resolve()
		await Promise.resolve()
	}
	clock.fire()
	await new Promise(function(resolve) { setTimeout(resolve, 0) })
	clock.fire()
}

function layerWrappers(w) {
	var out = []
	var nodes = w.document.body.childNodes
	for (var i = 0; i < nodes.length; i++) {
		var n = nodes[i]
		if (n.nodeType === 1 && typeof n.getAttribute === "function" &&
			n.getAttribute("data-route-layer") != null) {
			out.push(n)
		}
	}
	return out
}

function wrapperById(w, id) {
	var wraps = layerWrappers(w)
	for (var i = 0; i < wraps.length; i++) {
		if (wraps[i].getAttribute("data-route-layer") === id) return wraps[i]
	}
	return null
}

function findNode(node, predicate) {
	if (node != null && predicate(node)) return node
	var kids = (node && node.childNodes) || []
	for (var i = 0; i < kids.length; i++) {
		var found = findNode(kids[i], predicate)
		if (found) return found
	}
	return null
}

function findByTag(node, tag) {
	return findNode(node, function(n) { return n.nodeType === 1 && n.nodeName === tag })
}

function findByClass(root, cls) {
	return findNode(root, function(n) {
		return n.nodeType === 1 && n.getAttribute && n.getAttribute("class") === cls
	})
}

function allByTag(root, tag) {
	var out = []
	findNode(root, function(n) {
		if (n.nodeType === 1 && n.nodeName === tag) out.push(n)
		return false
	})
	return out
}

function textContent(node) {
	if (node == null) return ""
	if (node.nodeType === 3) return node.nodeValue || ""
	var out = ""
	var kids = node.childNodes || []
	for (var i = 0; i < kids.length; i++) out += textContent(kids[i])
	return out
}

function click(el, overrides) {
	var event = {
		type: "click", button: 0, which: 1,
		ctrlKey: false, metaKey: false, shiftKey: false, altKey: false,
	}
	if (overrides) {
		Object.keys(overrides).forEach(function(k) { event[k] = overrides[k] })
	}
	el.dispatchEvent(event)
}

function chainState(w) {
	var state = w.history.state
	return state && state[LAYER_STATE_KEY] ? state[LAYER_STATE_KEY] : null
}

async function scenarioMainChain(check) {
	var e = createEnv()
	var counts = {listInit: 0, listRemove: 0, itemInit: 0, itemRemove: 0, lastItemAttrs: null}

	var List = {
		oninit: function() { counts.listInit++ },
		onremove: function() { counts.listRemove++ },
		view: function() {
			return h("section", {className: "list-panel"}, [
				h("h1", "List page"),
				h("input", {placeholder: "draft-box"}),
				h(e.route.Link, {
					href: "/item/:id", params: {id: 1},
					options: {layer: true}, className: "list-go-one",
				}, "Open list item 1"),
			])
		},
	}

	var Item = {
		oninit: function() { counts.itemInit++ },
		onremove: function() { counts.itemRemove++ },
		view: function(vnode) {
			counts.lastItemAttrs = vnode.attrs
			var nextId = String(Number(vnode.attrs.id) + 1)
			return h("article", {className: "item-card"}, [
				"item:" + vnode.attrs.id,
				vnode.attrs.caller ? " caller:" + vnode.attrs.caller : "",
				h(e.route.Link, {
					href: "/item/:id", params: {id: nextId},
					options: {layer: true}, className: "next-link",
				}, "Next detail"),
			])
		},
	}

	var About = {view: function() { return h("section", {className: "about"}, "ABOUT PAGE") }}
	var Other = {view: function() { return h("section", {className: "other"}, "OTHER PAGE") }}

	e.w.location.href = "/list"
	e.route(e.w.document.body, "/list", {
		"/list": List,
		"/item/:id": {onmatch: function() { return Item }, render: function(v) { return h("main", {className: "detail-shell"}, v) }},
		"/about": About,
		"/other": Other,
	})
	await settle(e.clock)
	check(e.errors.length === 0, "main: initial render errors: " + e.errors.join(" | "))

	// ---- initial direct visit: exactly one full page -----------------------
	check(e.route.get() === "/list", "main: route.get is /list after init, got " + e.route.get())
	var initialLayers = e.route.layers()
	check(Array.isArray(initialLayers) && initialLayers.length === 1, "main: direct visit has one layer")
	var L0 = initialLayers[0]
	check(typeof L0.id === "string" && L0.id.length > 0, "main: layer id is a non-empty string")
	check(L0.path === "/list", "main: initial layer path /list")
	check(JSON.stringify(L0.params) === "{}", "main: initial layer params are empty object")
	check(e.w.location.pathname === "/list", "main: history URL is /list")
	var listWrapper = wrapperById(e.w, L0.id)
	check(listWrapper != null, "main: list wrapper div exists under root")
	check(listWrapper.getAttribute("data-route-layer") === L0.id, "main: wrapper data-route-layer is id")
	check(listWrapper.getAttribute("data-route-active") === "true", "main: sole layer active")
	check(layerWrappers(e.w).length === 1, "main: exactly one layer wrapper in DOM")

	var listSection = findByTag(listWrapper, "SECTION")
	var listInput = findByTag(listSection, "INPUT")
	check(listSection != null && listInput != null, "main: list section and input rendered")
	listInput.value = "unsaved"
	listSection.scrollTop = 41
	var listInputNode = listInput
	var listSectionNode = listSection
	check(counts.listInit === 1 && counts.listRemove === 0, "main: List oninit once, no onremove")

	// route.layers() returns detached copies
	var copied = e.route.layers()
	copied[0].id = "MUTATED"
	copied[0].params.sneaky = true
	copied.push({id: "x", path: "y", params: {}})
	var again = e.route.layers()
	check(again.length === 1 && again[0].id === L0.id, "main: route.layers() array/id is a copy")
	check(again[0].params.sneaky == null, "main: route.layers() params is a detached copy")

	// ---- list -> detail 1 via route.set(..., {layer:true}) ---------------
	e.route.set("/item/:id", {id: 1}, {layer: true, state: {caller: "d1"}})
	await settle(e.clock)
	check(e.errors.length === 0, "main: d1 render errors: " + e.errors.join(" | "))

	var l1 = e.route.layers()
	check(l1.length === 2, "main: after layer nav chain has 2 layers, got " + l1.length)
	check(l1[0].path === "/list" && l1[1].path === "/item/1", "main: chain paths list,/item/1")
	var D1 = l1[1]
	check(L0.id !== D1.id && D1.id.length > 0, "main: detail layer gets a distinct stable id")
	check(e.route.get() === "/item/1", "main: route.get represents top /item/1")
	check(e.route.param("id") === "1", "main: route.param('id') is 1")
	check(e.route.param("caller") === "d1", "main: caller state field reaches route.param")
	check(e.route.param().id === "1" && e.route.param().caller === "d1", "main: route.param() returns top params")
	check(!(LAYER_STATE_KEY in e.route.param()), "main: router metadata absent from route.param()")
	check(counts.lastItemAttrs != null && !(LAYER_STATE_KEY in counts.lastItemAttrs),
		"main: router metadata absent from component attrs")
	check(counts.lastItemAttrs.caller === "d1", "main: component attrs keep caller field")
	check(e.w.history.state.caller === "d1", "main: history.state preserves caller field")
	check(e.w.location.pathname === "/item/1", "main: address bar URL /item/1")

	var stateJson1 = JSON.parse(JSON.stringify(e.w.history.state))
	var cs1 = stateJson1[LAYER_STATE_KEY]
	check(cs1 != null && Array.isArray(cs1.layers) && cs1.layers.length === 2,
		"main: history state carries JSON-serializable 2-layer chain")
	check(cs1.layers[0].id === L0.id && cs1.layers[1].id === D1.id, "main: serialized chain keeps ids")
	check(cs1.layers[0].path === "/list" && cs1.layers[1].path === "/item/1", "main: serialized chain keeps paths")
	check(chainState(e.w).layers.length === 2, "main: live history state chain readable")

	check(layerWrappers(e.w).length === 2, "main: two wrapper divs in DOM")
	var lw1 = wrapperById(e.w, L0.id)
	var dw1 = wrapperById(e.w, D1.id)
	check(lw1 === listWrapper, "main: background list wrapper DOM node identity retained")
	check(lw1.getAttribute("data-route-active") === "false", "main: background layer marked inactive")
	check(dw1.getAttribute("data-route-active") === "true", "main: top detail marked active")
	var d1Main = findByTag(dw1, "MAIN")
	check(d1Main != null && d1Main.nodeName === "MAIN", "main: resolver.render wraps detail in MAIN")
	check(textContent(dw1).indexOf("item:1") >= 0, "main: detail 1 content rendered through resolver")
	var d1MainNode = d1Main
	check(findByTag(lw1, "INPUT") === listInputNode, "main: background input DOM object retained")
	check(listInputNode.value === "unsaved", "main: background input value retained")
	check(listSectionNode.scrollTop === 41, "main: background container scrollTop retained")
	check(counts.listInit === 1 && counts.listRemove === 0, "main: opening detail does not rerun/remove List")
	check(counts.itemInit === 1 && counts.itemRemove === 0, "main: detail 1 component created once")

	// ---- detail 1 -> detail 2 through a real Layer Link click -------------
	var nextLink = findByClass(dw1, "next-link")
	check(nextLink != null && nextLink.nodeName === "A", "main: next-detail Link anchor present")
	check(nextLink.getAttribute("href") === "/item/2", "main: Link href built with params")
	click(nextLink)
	await settle(e.clock)
	check(e.errors.length === 0, "main: d2 link render errors: " + e.errors.join(" | "))

	var l2 = e.route.layers()
	check(l2.length === 3, "main: second stacked navigation gives 3 layers")
	check(l2.map(function(x) { return x.path }).join(",") === "/list,/item/1,/item/2",
		"main: chain paths list,/item/1,/item/2")
	check(l2[0].id === L0.id && l2[1].id === D1.id, "main: earlier layer ids stable when stacking")
	var D2 = l2[2]
	check(D2.id !== D1.id, "main: detail 2 has its own layer id (same component type, different params)")
	check(D2.params.id === "2", "main: detail 2 params id=2")
	check(l2[1].params.id === "1" && l2[1].params.caller === "d1",
		"main: detail 1 params snapshot frozen at its resolution")
	check(l2[2].params.caller == null, "main: detail 2 (Link, no state) has no caller field")
	check(e.route.param("id") === "2", "main: route.param follows newest top")
	check(wrapperById(e.w, L0.id) === listWrapper, "main: list wrapper still the same node after second stack")
	check(wrapperById(e.w, D1.id) === dw1, "main: detail 1 wrapper same node after stacking above it")
	check(findByTag(wrapperById(e.w, D1.id), "MAIN") === d1MainNode, "main: resolver-rendered background MAIN node retained")
	check(findByTag(listWrapper, "INPUT") === listInputNode &&
		listInputNode.value === "unsaved" && listSectionNode.scrollTop === 41,
		"main: list input object/value/scroll preserved through two stacks")
	check(counts.listInit === 1 && counts.listRemove === 0, "main: List lifecycle untouched by stacking")
	check(counts.itemInit === 2 && counts.itemRemove === 0, "main: two distinct Item instances for id1/id2")
	var d2Wrapper = wrapperById(e.w, D2.id)
	var d2Article = findByTag(d2Wrapper, "ARTICLE")
	check(d2Article != null && textContent(d2Article).indexOf("item:2") >= 0, "main: detail 2 article content")
	check(layerWrappers(e.w).map(function(n) { return n.getAttribute("data-route-active") }).join(",") ===
		"false,false,true", "main: active flags false,false,true")

	// ---- layer + replace: replace only the top slot -----------------------
	var beforeReplace = {p: e.spy.pushes, r: e.spy.replaces}
	e.route.set("/item/:id", {id: 3}, {layer: true, replace: true, state: {caller: "replaced"}})
	await settle(e.clock)
	check(e.errors.length === 0, "main: replace render errors: " + e.errors.join(" | "))
	var l3 = e.route.layers()
	check(l3.length === 3, "main: layer+replace keeps chain depth at 3")
	check(l3.map(function(x) { return x.id }).join(",") === [L0.id, D1.id, D2.id].join(","),
		"main: layer+replace keeps the same top layer id slot")
	check(l3[2].path === "/item/3" && l3[2].params.id === "3" && l3[2].params.caller === "replaced",
		"main: replaced top has new path/params/state")
	check(e.route.get() === "/item/3" && e.route.param("caller") === "replaced", "main: replaced top is current")
	check(e.spy.pushes === beforeReplace.p, "main: layer+replace does not push a history record")
	check(e.spy.replaces > beforeReplace.r, "main: layer+replace uses replaceState")
	check(layerWrappers(e.w).length === 3, "main: replace leaves no ghost wrapper")
	var d2ArticleAfter = findByTag(wrapperById(e.w, D2.id), "ARTICLE")
	check(d2ArticleAfter === d2Article, "main: replace reuses the top layer DOM node (same id slot)")
	check(textContent(d2ArticleAfter).indexOf("item:3") >= 0, "main: replaced article shows item:3")
	check(counts.itemInit === 2 && counts.itemRemove === 0, "main: replace reuses the Item instance")
	check(e.w.location.pathname === "/item/3" && e.w.history.state.caller === "replaced",
		"main: URL and state after replace")

	// ---- route.close(): back one real record, chain loses top ------------
	var backsBeforeClose1 = e.spy.backs
	e.route.close()
	await settle(e.clock)
	check(e.spy.backs === backsBeforeClose1 + 1, "main: close with multiple layers calls history.back once")
	check(e.errors.length === 0, "main: close1 render errors: " + e.errors.join(" | "))
	var c1 = e.route.layers()
	check(c1.length === 2, "main: close removes the top layer -> 2")
	check(c1.map(function(x) { return x.id }).join(",") === [L0.id, D1.id].join(","),
		"main: close restores the previous entry chain ids")
	check(e.route.get() === "/item/1" && e.route.param("id") === "1" && e.route.param("caller") === "d1",
		"main: close restores top params of detail 1")
	check(layerWrappers(e.w).length === 2, "main: two wrappers after close")
	check(wrapperById(e.w, D2.id) == null, "main: closed top wrapper removed from DOM")
	check(wrapperById(e.w, D1.id).getAttribute("data-route-active") === "true", "main: detail 1 active after close")
	check(wrapperById(e.w, L0.id).getAttribute("data-route-active") === "false", "main: list inactive after close")
	check(counts.itemRemove === 1, "main: closed detail component onremove fired once")
	check(counts.listInit === 1 && counts.listRemove === 0, "main: list still alive after close")
	check(findByTag(wrapperById(e.w, L0.id), "INPUT") === listInputNode &&
		listInputNode.value === "unsaved" && listSectionNode.scrollTop === 41,
		"main: list state intact after closing upper layer")
	check(findByTag(wrapperById(e.w, D1.id), "MAIN") === d1MainNode, "main: detail1 resolver shell retained after close")
	check(e.w.location.pathname === "/item/1", "main: URL back to /item/1")

	// ---- close again all the way to the list entry -----------------------
	var backsBeforeClose2 = e.spy.backs
	e.route.close()
	await settle(e.clock)
	check(e.spy.backs === backsBeforeClose2 + 1, "main: second close calls history.back once")
	var c2 = e.route.layers()
	check(c2.length === 1 && c2[0].id === L0.id && c2[0].path === "/list",
		"main: second close restores the single list layer with same id")
	check(e.route.get() === "/list", "main: back at /list")
	check(layerWrappers(e.w).length === 1 && wrapperById(e.w, L0.id) === listWrapper,
		"main: original list wrapper node survives closing every detail")
	check(findByTag(listWrapper, "INPUT") === listInputNode &&
		listInputNode.value === "unsaved" && listSectionNode.scrollTop === 41,
		"main: list input/value/scroll survive full close")
	check(counts.listInit === 1 && counts.listRemove === 0, "main: List oninit never reran / onremove never fired")
	check(counts.itemRemove === 2, "main: both detail instances removed")

	// close with a single layer is a no-op and creates no history record
	var closeNoop = {p: e.spy.pushes, r: e.spy.replaces, b: e.spy.backs}
	e.route.close()
	await settle(e.clock)
	check(e.route.layers().length === 1 && e.route.get() === "/list", "main: close on single layer is no-op")
	check(e.spy.pushes === closeNoop.p && e.spy.replaces === closeNoop.r && e.spy.backs === closeNoop.b,
		"main: single-layer close touches no history API")

	// ---- browser forward: removed layers are recreated -------------------
	e.w.history.forward()
	await settle(e.clock)
	var f1 = e.route.layers()
	check(f1.length === 2 && f1.map(function(x) { return x.id }).join(",") === [L0.id, D1.id].join(","),
		"main: forward restores detail-1 chain ids")
	check(e.route.get() === "/item/1", "main: forward URL /item/1")
	check(counts.itemInit === 3, "main: removed detail 1 re-created as a new instance on forward")
	var f1D1Main = findByTag(wrapperById(e.w, D1.id), "MAIN")
	check(f1D1Main !== d1MainNode, "main: forwarded detail 1 gets fresh DOM nodes")
	check(wrapperById(e.w, L0.id) === listWrapper && counts.listInit === 1,
		"main: list instance retained across forward")
	check(findByTag(wrapperById(e.w, L0.id), "INPUT") === listInputNode, "main: list input node still same on forward")

	e.w.history.forward()
	await settle(e.clock)
	var f2 = e.route.layers()
	check(f2.length === 3 && f2.map(function(x) { return x.id }).join(",") === [L0.id, D1.id, D2.id].join(","),
		"main: second forward restores the three-layer entry")
	check(f2[2].path === "/item/3" && f2[2].params.id === "3" && f2[2].params.caller === "replaced",
		"main: forward restores replaced top path/params")
	check(e.route.param("caller") === "replaced", "main: top param after forward")
	check(counts.itemInit === 4, "main: removed detail 2 re-created on forward; retained D1 not re-inited")
	check(findByTag(wrapperById(e.w, D1.id), "MAIN") === f1D1Main,
		"main: D1 instance/DOM from first forward stays live while D2 is restored above it")
	check(wrapperById(e.w, L0.id) === listWrapper, "main: list wrapper still original after forwards")

	// ---- ordinary navigation ends the chain; back restores it ------------
	var normalBefore = e.spy.pushes
	e.route.set("/about", null, {state: {via: "normal"}})
	await settle(e.clock)
	var n1 = e.route.layers()
	check(n1.length === 1 && n1[0].path === "/about", "main: ordinary nav collapses chain to one page")
	check([L0.id, D1.id, D2.id].indexOf(n1[0].id) < 0, "main: ordinary nav mints a fresh layer id")
	check(e.route.get() === "/about" && e.route.param("via") === "normal", "main: ordinary nav params/state")
	check(layerWrappers(e.w).length === 1, "main: single wrapper after ordinary nav")
	check(textContent(e.w.document.body).indexOf("ABOUT PAGE") >= 0, "main: about page rendered full")
	check(counts.listRemove === 1, "main: ordinary navigation removes the background List")
	check(e.spy.pushes === normalBefore + 1, "main: ordinary nav pushes exactly one record")

	e.w.history.back()
	await settle(e.clock)
	var nb = e.route.layers()
	check(nb.length === 3 && nb.map(function(x) { return x.id }).join(",") === [L0.id, D1.id, D2.id].join(","),
		"main: back after ordinary nav restores the layered history entry")
	check(e.route.get() === "/item/3", "main: back returns to layered top URL")
	check(counts.listInit === 2, "main: List re-created after ordinary-nav back")
	check(findByTag(wrapperById(e.w, L0.id), "INPUT") !== listInputNode,
		"main: restored list is a fresh component instance/DOM")

	// ---- a new branch discards the forward stack (no ghost layers) ------
	e.route.set("/other", null)
	await settle(e.clock)
	check(e.route.get() === "/other" && e.route.layers().length === 1, "main: branch navigation shows /other single page")
	e.w.history.forward()
	await settle(e.clock)
	check(e.route.get() === "/other" && e.route.layers().length === 1,
		"main: forward after branching is discarded; no ghost layers return")
	check(e.errors.length === 0, "main: final errors: " + e.errors.join(" | "))
}

async function scenarioLinksAndModifiers(check) {
	var e = createEnv()
	var userClicks = 0

	var Home = {
		view: function() {
			return h("div", [
				h(e.route.Link, {href: "/a/:id", params: {id: 1}, options: {layer: true}, className: "lk-layer",
					onclick: function() { userClicks++ }}, "Layer link"),
				h(e.route.Link, {href: "/a/:id", params: {id: 2}, options: {layer: true}, className: "lk-ctrl"}, "Ctrl link"),
				h(e.route.Link, {href: "/a/:id", params: {id: 3}, options: {layer: true}, disabled: true,
					className: "lk-dis"}, "Disabled link"),
				h(e.route.Link, {href: "/normal2", className: "lk-normal"}, "Normal link"),
			])
		},
	}
	var A = {view: function(v) { return h("article", "A2:" + v.attrs.id) }}
	var Normal2 = {view: function() { return h("section", "NORMAL2") }}

	e.w.location.href = "/home2"
	e.route(e.w.document.body, "/home2", {"/home2": Home, "/a/:id": A, "/normal2": Normal2})
	await settle(e.clock)
	check(e.errors.length === 0, "links: init errors: " + e.errors.join(" | "))
	check(e.route.get() === "/home2", "links: home resolved")

	var layerLink = findByClass(e.w.document.body, "lk-layer")
	var ctrlLink = findByClass(e.w.document.body, "lk-ctrl")
	var disLink = findByClass(e.w.document.body, "lk-dis")
	var normalLink = findByClass(e.w.document.body, "lk-normal")
	check(layerLink != null && layerLink.getAttribute("href") === "/a/1", "links: layer Link href /a/1")
	check(ctrlLink != null && ctrlLink.getAttribute("href") === "/a/2", "links: modifier Link href /a/2")
	check(normalLink != null && normalLink.getAttribute("href") === "/normal2", "links: plain Link href")
	check(disLink != null && disLink.getAttribute("aria-disabled") === "true", "links: disabled aria-disabled")
	check(disLink.getAttribute("href") == null, "links: disabled link has no href")

	click(layerLink)
	await settle(e.clock)
	check(e.route.get() === "/a/1", "links: plain click on layer Link navigates")
	check(e.route.layers().length === 2 && e.route.layers()[1].path === "/a/1", "links: Link options.layer stacks")
	check(userClicks === 1, "links: user onclick still runs for Link")
	check(textContent(e.w.document.body).indexOf("A2:1") >= 0, "links: target rendered")

	var pBefore = e.spy.pushes
	click(ctrlLink, {ctrlKey: true})
	await settle(e.clock)
	check(e.route.get() === "/a/1" && e.route.layers().length === 2, "links: ctrl-click suppressed")
	check(e.spy.pushes === pBefore, "links: ctrl-click pushed no history")

	click(ctrlLink, {metaKey: true})
	await settle(e.clock)
	check(e.route.get() === "/a/1" && e.route.layers().length === 2, "links: meta-click suppressed")

	click(ctrlLink, {shiftKey: true})
	await settle(e.clock)
	check(e.route.get() === "/a/1" && e.route.layers().length === 2, "links: shift-click suppressed")

	click(ctrlLink, {altKey: true})
	await settle(e.clock)
	check(e.route.get() === "/a/1" && e.route.layers().length === 2, "links: alt-click suppressed")
	check(e.spy.pushes === pBefore, "links: modifier clicks pushed no history")

	click(disLink)
	await settle(e.clock)
	check(e.route.get() === "/a/1" && e.route.layers().length === 2, "links: disabled Link click inert")
	check(textContent(e.w.document.body).indexOf("A2:1") >= 0, "links: still showing A2:1")

	click(normalLink)
	await settle(e.clock)
	check(e.route.get() === "/normal2", "links: plain Link navigates to /normal2")
	check(e.route.layers().length === 1 && e.route.layers()[0].path === "/normal2",
		"links: Link without layer ends background chain")
	check(textContent(e.w.document.body).indexOf("NORMAL2") >= 0, "links: normal page rendered")

	e.w.history.back()
	await settle(e.clock)
	check(e.route.get() === "/a/1" && e.route.layers().length === 2,
		"links: back from plain Link restores the stacked Link entry")
	check(e.errors.length === 0, "links: final errors: " + e.errors.join(" | "))
}

async function scenarioRefreshAndDeepLink(check) {
	// ---- resolver.render background + refresh rebuild --------------------
	var e = createEnv()
	var c3 = {boardInit: 0, boardRemove: 0, detailInit: 0, boardMatch: 0, alphaMatch: 0, betaMatch: 0}

	var Board = {
		oninit: function() { c3.boardInit++ },
		onremove: function() { c3.boardRemove++ },
		view: function() {
			return h("div", {className: "board-inner"}, [h("span", "BOARD-INNER"), h("input", {placeholder: "board-draft"})])
		},
	}
	var Detail3 = {
		oninit: function() { c3.detailInit++ },
		view: function(v) { return h("p", {className: "detail3"}, "DETAIL3:" + v.attrs.code) },
	}
	var routes3 = {
		"/board": {onmatch: function() { c3.boardMatch++; return Board }, render: function(v) { return h("section", {className: "board-shell"}, v) }},
		"/detail/:code": {
			onmatch: function(params) {
				if (params.code === "alpha") c3.alphaMatch++
				if (params.code === "beta") c3.betaMatch++
				return Detail3
			},
			render: function(v) { return h("main", {className: "detail-shell"}, v) },
		},
	}

	e.w.location.href = "/board"
	e.route(e.w.document.body, "/board", routes3)
	await settle(e.clock)
	check(e.errors.length === 0, "refresh: board init errors: " + e.errors.join(" | "))
	check(e.route.get() === "/board", "refresh: board resolved")

	var boardLayer = e.route.layers()[0]
	var boardWrapper = wrapperById(e.w, boardLayer.id)
	var boardShell = findByTag(boardWrapper, "SECTION")
	check(boardShell != null && boardShell.getAttribute("class") === "board-shell",
		"refresh: background route uses resolver.render shell")
	var boardInput = findByTag(boardShell, "INPUT")
	boardInput.value = "board-unsaved"
	boardShell.scrollTop = 77
	var boardInputNode = boardInput
	var boardShellNode = boardShell
	var boardInitsAtBoard = c3.boardInit

	e.route.set("/detail/:code", {code: "alpha"}, {layer: true})
	await settle(e.clock)
	e.route.set("/detail/:code", {code: "beta"}, {layer: true})
	await settle(e.clock)
	check(e.errors.length === 0, "refresh: stacking errors: " + e.errors.join(" | "))

	var beforeRefresh = e.route.layers()
	check(beforeRefresh.length === 3, "refresh: built 3-layer chain")
	check(beforeRefresh.map(function(l) { return l.path }).join(",") === "/board,/detail/alpha,/detail/beta",
		"refresh: chain paths")
	check(beforeRefresh[1].params.code === "alpha" && beforeRefresh[2].params.code === "beta",
		"refresh: layer params resolved from route")
	check(wrapperById(e.w, beforeRefresh[0].id) === boardWrapper, "refresh: board wrapper node retained while stacking")
	check(findByTag(wrapperById(e.w, beforeRefresh[0].id), "SECTION") === boardShellNode,
		"refresh: resolver-rendered board shell node retained")
	check(findByTag(boardShellNode, "INPUT") === boardInputNode &&
		boardInputNode.value === "board-unsaved" && boardShellNode.scrollTop === 77,
		"refresh: live board input/scroll preserved under stacked details")
	check(c3.boardInit === boardInitsAtBoard && c3.boardRemove === 0, "refresh: board lifecycle stable while stacking")
	check(c3.boardMatch === 1 && c3.alphaMatch === 1 && c3.betaMatch === 1,
		"refresh: retained background layers do not re-run onmatch while stacking")

	var boardInitsAtRefresh = c3.boardInit
	var detailInitsAtRefresh = c3.detailInit
	var boardMatchAtRefresh = c3.boardMatch
	var alphaMatchAtRefresh = c3.alphaMatch
	var betaMatchAtRefresh = c3.betaMatch

	var serialized = JSON.stringify(e.w.history.state)
	var parsed = JSON.parse(serialized)
	check(parsed[LAYER_STATE_KEY] != null, "refresh: history state chain is JSON serializable")
	check(parsed[LAYER_STATE_KEY].layers.map(function(l) { return l.id }).join(",") ===
		beforeRefresh.map(function(l) { return l.id }).join(","), "refresh: serialized ids match")
	check(parsed[LAYER_STATE_KEY].layers.map(function(l) { return l.path }).join(",") ===
		"/board,/detail/alpha,/detail/beta", "refresh: serialized paths match")

	// Simulate a browser reload of the current history entry: tear the old app
	// down but keep the same window/history/location, then boot a fresh router
	// and renderer against the same DOM root.
	e.mr.mount(e.w.document.body, null)
	await Promise.resolve()
	var clock2 = throttleMock()
	var errors2 = []
	var mr2 = mountRedraw(rendererFactory(), clock2.schedule,
		{error: function(err) { errors2.push(String(err && err.stack ? err.stack : err)) }})
	var route2 = routerFactory(e.w, mr2)
	route2.prefix = ""
	route2(e.w.document.body, "/board", routes3)
	await settle(clock2)
	check(errors2.length === 0, "refresh: rebuilt router errors: " + errors2.join(" | "))

	var afterRefresh = route2.layers()
	check(afterRefresh.length === 3, "refresh: reloaded entry rebuilds same chain depth")
	check(afterRefresh.map(function(l) { return l.id }).join(",") ===
		beforeRefresh.map(function(l) { return l.id }).join(","), "refresh: rebuilt chain has identical layer ids")
	check(afterRefresh.map(function(l) { return l.path }).join(",") ===
		beforeRefresh.map(function(l) { return l.path }).join(","), "refresh: rebuilt chain has same paths")
	check(afterRefresh[1].params.code === "alpha" && afterRefresh[2].params.code === "beta",
		"refresh: rebuilt layers re-resolve params")
	var wrapsR = layerWrappers(e.w)
	check(wrapsR.length === 3, "refresh: three wrapper divs after reload")
	check(wrapsR.map(function(n) { return n.getAttribute("data-route-layer") }).join(",") ===
		beforeRefresh.map(function(l) { return l.id }).join(","), "refresh: wrapper id attributes rebuilt")
	check(wrapsR[2].getAttribute("data-route-active") === "true" &&
		wrapsR[0].getAttribute("data-route-active") === "false", "refresh: active flags rebuilt")
	var rebuiltBoardShell = findByTag(wrapsR[0], "SECTION")
	check(rebuiltBoardShell != null && rebuiltBoardShell.getAttribute("class") === "board-shell",
		"refresh: background resolver.render rebuilt")
	var rebuiltAlphaMain = findByTag(wrapsR[1], "MAIN")
	check(rebuiltAlphaMain != null && rebuiltAlphaMain.getAttribute("class") === "detail-shell",
		"refresh: middle detail resolver.render rebuilt")
	check(textContent(wrapsR[2]).indexOf("DETAIL3:beta") >= 0, "refresh: top detail rendered")
	check(c3.boardInit === boardInitsAtRefresh + 1, "refresh: fresh Board instance (state not revived)")
	check(c3.detailInit === detailInitsAtRefresh + 2, "refresh: fresh Detail instances for alpha/beta")
	check(c3.boardMatch === boardMatchAtRefresh + 1 &&
		c3.alphaMatch === alphaMatchAtRefresh + 1 &&
		c3.betaMatch === betaMatchAtRefresh + 1,
		"refresh: every rebuilt layer runs onmatch once again")
	var newBoardInput = findByTag(findByTag(wrapsR[0], "SECTION"), "INPUT")
	check(newBoardInput !== boardInputNode && newBoardInput.value === "",
		"refresh: new DOM/input without pre-reload value")

	// ---- independent deep link in a brand-new window is a single page -----
	var e4 = createEnv()
	var deepInits = 0
	var Deep = {oninit: function() { deepInits++ }, view: function(v) { return h("main", {className: "deep"}, "DEEP " + v.attrs.code) }}
	var List4 = {view: function() { return h("section", {className: "guessed-list"}, "SHOULD-NOT-APPEAR") }}
	e4.w.location.href = "/detail/zzz"
	e4.route(e4.w.document.body, "/board", {"/board": List4, "/detail/:code": Deep})
	await settle(e4.clock)
	check(e4.errors.length === 0, "deeplink: errors: " + e4.errors.join(" | "))
	check(e4.route.get() === "/detail/zzz", "deeplink: direct detail URL resolved")
	var dl = e4.route.layers()
	check(dl.length === 1, "deeplink: new window shows exactly one layer")
	check(dl[0].path === "/detail/zzz" && dl[0].params.code === "zzz", "deeplink: path and params")
	check(typeof dl[0].id === "string" && dl[0].id.length > 0, "deeplink: single layer has id")
	check(layerWrappers(e4.w).length === 1, "deeplink: one wrapper only")
	check(textContent(e4.w.document.body).indexOf("SHOULD-NOT-APPEAR") < 0,
		"deeplink: no list background guessed from detail address")
	check(findByClass(e4.w.document.body, "guessed-list") == null, "deeplink: list component never rendered")
	check(textContent(e4.w.document.body).indexOf("DEEP zzz") >= 0, "deeplink: detail is the full page")
	check(e4.w.location.pathname === "/detail/zzz", "deeplink: URL stays detail")
	var dlState = JSON.parse(JSON.stringify(e4.w.history.state))[LAYER_STATE_KEY]
	check(dlState != null && dlState.layers.length === 1 && dlState.layers[0].path === "/detail/zzz",
		"deeplink: state chain is single detail")
	check(deepInits === 1, "deeplink: one component instance")
}

async function scenarioPrefix(check) {
	var e = createEnv()
	e.route.prefix = "#!" // restore the library default hash prefix

	var PList = {view: function() { return h("section", "PREFIX-LIST") }}
	var PItem = {view: function(v) { return h("article", "PREFIX-ITEM " + v.attrs.id) }}

	e.w.location.hash = "#!/list"
	e.route(e.w.document.body, "/list", {"/list": PList, "/item/:id": PItem})
	await settle(e.clock)
	check(e.errors.length === 0, "prefix: init errors: " + e.errors.join(" | "))
	check(e.route.get() === "/list", "prefix: hash-prefixed initial path")
	check(e.w.location.hash === "#!/list", "prefix: initial hash URL")

	e.route.set("/item/:id", {id: 9}, {layer: true})
	await settle(e.clock)
	check(e.errors.length === 0, "prefix: layer errors: " + e.errors.join(" | "))
	check(e.route.get() === "/item/9" && e.route.param("id") === "9", "prefix: layered route resolves")
	check(e.w.location.hash === "#!/item/9", "prefix: layered URL keeps hash prefix")
	var pl = e.route.layers()
	check(pl.length === 2 && pl[0].path === "/list" && pl[1].path === "/item/9", "prefix: chain paths")
	check(textContent(e.w.document.body).indexOf("PREFIX-ITEM 9") >= 0, "prefix: content rendered")

	var linkVnode = e.route.Link.view({
		attrs: {href: "/item/:id", params: {id: 4}, options: {layer: true}},
		children: ["go"],
	})
	check(linkVnode.attrs.href === "#!/item/4", "prefix: Link href includes prefix")
}

async function scenarioReplaceEdgeCases(check) {
	// layer + replace on a single-page entry replaces that one page in place.
	var e = createEnv()
	var RList = {view: function() { return h("section", "R-LIST") }}
	var RItem = {view: function(v) { return h("article", "R-ITEM " + v.attrs.id) }}

	e.w.location.href = "/rlist"
	e.route(e.w.document.body, "/rlist", {"/rlist": RList, "/ritem/:id": RItem})
	await settle(e.clock)
	check(e.errors.length === 0, "replace-edge: init errors: " + e.errors.join(" | "))
	var id0 = e.route.layers()[0].id
	var p0 = e.spy.pushes
	var r0 = e.spy.replaces

	e.route.set("/ritem/:id", {id: 5}, {layer: true, replace: true})
	await settle(e.clock)
	check(e.errors.length === 0, "replace-edge: layer+replace errors: " + e.errors.join(" | "))
	var l = e.route.layers()
	check(l.length === 1, "replace-edge: layer+replace on one page stays one layer")
	check(l[0].id === id0, "replace-edge: layer+replace keeps the same layer id/slot")
	check(l[0].path === "/ritem/5" && l[0].params.id === "5", "replace-edge: slot path/params swapped")
	check(e.route.get() === "/ritem/5", "replace-edge: route.get updated")
	check(e.spy.pushes === p0, "replace-edge: no pushState for layer+replace")
	check(e.spy.replaces > r0, "replace-edge: replaceState used")
	check(layerWrappers(e.w).length === 1 && wrapperById(e.w, id0) != null,
		"replace-edge: single wrapper with same id")
	check(textContent(e.w.document.body).indexOf("R-ITEM 5") >= 0, "replace-edge: replaced content rendered")

	// Plain replace (no layer) is an ordinary single-page switch that ends the
	// chain and mints a fresh layer id.
	var idBefore = e.route.layers()[0].id
	var p1 = e.spy.pushes
	var r1 = e.spy.replaces
	e.route.set("/rlist", null, {replace: true})
	await settle(e.clock)
	var l2 = e.route.layers()
	check(l2.length === 1 && l2[0].path === "/rlist", "replace-edge: plain replace shows list as one page")
	check(l2[0].id !== idBefore, "replace-edge: plain replace mints a fresh layer id")
	check(e.spy.pushes === p1, "replace-edge: plain replace pushes no record")
	check(e.spy.replaces > r1, "replace-edge: plain replace uses replaceState")
	check(textContent(e.w.document.body).indexOf("R-LIST") >= 0, "replace-edge: list content rendered")
}

async function run(check) {
	await scenarioMainChain(check)
	await scenarioLinksAndModifiers(check)
	await scenarioRefreshAndDeepLink(check)
	await scenarioPrefix(check)
	await scenarioReplaceEdgeCases(check)
}

module.exports = {run: run, LAYER_STATE_KEY: LAYER_STATE_KEY}

// Allow direct execution for development: node api/tests/layered-navigation.cjs
if (require.main === module) {
	var count = 0
	run(function(condition, message) {
		if (!condition) throw new Error("CHECK FAILED: " + message)
		count++
	}).then(function() {
		console.log("LAYERED_NAVIGATION_OK checks=" + count)
	}).catch(function(err) {
		console.error(err)
		process.exitCode = 1
	})
}
