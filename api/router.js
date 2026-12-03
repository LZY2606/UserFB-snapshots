"use strict"

var Vnode = require("../render/vnode")
var hyperscript = require("../render/hyperscript")

var decodeURIComponentSafe = require("../util/decodeURIComponentSafe")
var buildPathname = require("../pathname/build")
var parsePathname = require("../pathname/parse")
var compileTemplate = require("../pathname/compileTemplate")
var censor = require("../util/censor")

var DEFAULT_OUTLET = "default"

module.exports = function($window, mountRedraw) {
	var p = Promise.resolve()

	var scheduled = false

	var ready = false
	var listening = false

	var compiled, fallbackRoute

	// Registered mount roots: `{name, dom, root}`. `root` is the component
	// currently mounted on `dom`, or `null` until the first committed
	// navigation renders into it.
	var outlets = []

	// The generation currently being prepared (waiting on one or more
	// `onmatch` promises), or `null` when no navigation is in flight.
	var activeGeneration = null

	// The last generation that was committed. Every outlet's rendered
	// component and the exposed route information all belong to it.
	var currentGeneration = null

	var currentPath, currentAttrs

	// Bumped on every navigation attempt. Settling a generation only takes
	// effect when its token is still current, so a late result from a
	// superseded navigation can never create stale components.
	var navToken = 0

	var SKIP = route.SKIP = {}

	function isComponent(comp) {
		return comp != null && (typeof comp.view === "function" || typeof comp === "function")
	}

	function normalizeComponent(comp) {
		return isComponent(comp) ? comp : "div"
	}

	var RESERVED_KEYS = {
		view: true, render: true, onmatch: true, oninit: true,
		oncreate: true, onbeforeupdate: true, onupdate: true,
		onbeforeremove: true, onremove: true,
	}

	// An outlet map is a plain object keyed by outlet name. It must not look
	// like a component or route resolver itself, and every entry must be a
	// component or a route resolver.
	function isOutletMap(payload) {
		if (payload == null || typeof payload !== "function" &&
			(payload.view || payload.onmatch || payload.render)) return false
		if (typeof payload !== "object") return false
		var names = Object.keys(payload)
		if (names.length === 0) return false
		for (var i = 0; i < names.length; i++) {
			if (RESERVED_KEYS[names[i]]) return false
			var entry = payload[names[i]]
			if (typeof entry !== "function" && (entry == null || typeof entry !== "object")) return false
		}
		return true
	}

	function makeOutletRoot(name) {
		return {
			onremove: function() {
				for (var i = 0; i < outlets.length; i++) {
					if (outlets[i].name === name) {
						outlets.splice(i, 1)
						break
					}
				}
				// The last mount root is gone: shut the whole router down.
				if (outlets.length === 0) {
					ready = false
					activeGeneration = null
					currentGeneration = null
					currentPath = null
					currentAttrs = null
					if (listening) {
						$window.removeEventListener("popstate", fireAsync, false)
						listening = false
					}
				}
			},
			view: function() {
				// Only the committed generation is ever read here, so every
				// outlet renders views from the same navigation.
				var gen = currentGeneration
				if (gen == null) return []
				var slot = gen.slots[name]
				if (slot == null) return []
				var vnode = Vnode(slot.component, currentAttrs.key, currentAttrs)
				if (slot.resolver) return slot.resolver.render(vnode)
				// Wrap in a fragment to preserve existing key semantics
				return [vnode]
			},
		}
	}

	function findOutlet(name) {
		for (var i = 0; i < outlets.length; i++) {
			if (outlets[i].name === name) return outlets[i]
		}
		return null
	}

	function discardGeneration(gen) {
		if (activeGeneration === gen) activeGeneration = null
	}

	function commitGeneration(gen) {
		// A newer navigation (or a redirect) superseded this one.
		if (activeGeneration !== gen) return

		// Outlets this generation doesn't redefine keep showing their previous
		// view, instead of a route that only renders the main content blanking
		// the auxiliary panel.
		if (currentGeneration != null) {
			var previousSlots = currentGeneration.slots
			for (var name in previousSlots) {
				if (!Object.prototype.hasOwnProperty.call(gen.slots, name)) {
					gen.slots[name] = previousSlots[name]
				}
			}
		}

		activeGeneration = null
		currentGeneration = gen
		currentPath = gen.path
		currentAttrs = gen.attrs

		// All outlets are swapped from the same generation in one step: the
		// main content and the auxiliary panel can never disagree.
		var redrawNeeded = false
		for (var i = 0; i < outlets.length; i++) {
			var outlet = outlets[i]
			if (!Object.prototype.hasOwnProperty.call(gen.slots, outlet.name)) continue
			if (outlet.root == null) {
				outlet.root = makeOutletRoot(outlet.name)
				mountRedraw.mount(outlet.dom, outlet.root)
			}
			else redrawNeeded = true
		}
		// A single scheduled redraw refreshes every already-mounted root.
		if (redrawNeeded) mountRedraw.redraw()
	}

	function resolveRoute() {
		scheduled = false
		// Consider the pathname holistically. The prefix might even be invalid,
		// but that's not our problem.
		var prefix = $window.location.hash
		if (route.prefix[0] !== "#") {
			prefix = $window.location.search + prefix
			if (route.prefix[0] !== "?") {
				prefix = $window.location.pathname + prefix
				if (prefix[0] !== "/") prefix = "/" + prefix
			}
		}
		// This seemingly useless `.concat()` speeds up the tests quite a bit,
		// since the representation is consistently a relatively poorly
		// optimized cons string.
		var path = prefix.concat()
			.replace(/(?:%[a-f89][a-f0-9])+/gim, decodeURIComponentSafe)
			.slice(route.prefix.length)
		var data = parsePathname(path)

		Object.assign(data.params, $window.history.state)

		var token = ++navToken

		loop(0)
		function loop(i) {
			for (; i < compiled.length; i++) {
				if (compiled[i].check(data)) {
					var payload = compiled[i].component
					var matchedRoute = compiled[i].route
					var outletMap = payload
					if (!isOutletMap(payload)) {
						outletMap = {}
						outletMap[DEFAULT_OUTLET] = payload
					}
					startGeneration(outletMap, i, matchedRoute)
					return
				}
			}

			if (path === fallbackRoute) {
				throw new Error("Could not resolve default route " + fallbackRoute + ".")
			}
			route.set(fallbackRoute, null, {replace: true})
		}

		function startGeneration(outletMap, routeIndex, matchedRoute) {
			if (activeGeneration != null) discardGeneration(activeGeneration)

			var gen = {
				token: token,
				path: path,
				attrs: data.params,
				routeIndex: routeIndex,
				slots: {},
				pending: 0,
				skipped: false,
			}

			Object.keys(outletMap).forEach(function(name) {
				var outletPayload = outletMap[name]
				var slot = {component: null, resolver: null}
				gen.slots[name] = slot

				// There's no understating how much I *wish* I could
				// use `async`/`await` here...
				if (outletPayload.view || typeof outletPayload === "function") {
					slot.component = normalizeComponent(outletPayload)
					slot.resolver = outletPayload.render ? outletPayload : null
				}
				else if (outletPayload.onmatch) {
					gen.pending++
					p.then(function() {
						return outletPayload.onmatch(data.params, path, matchedRoute)
					}).then(function(comp) {
						settleOutlet(gen, name, outletPayload, comp)
					}, gen.path === fallbackRoute ? null : function(e) {
						failGeneration(gen, e)
					})
				}
				else {
					slot.component = "div"
					slot.resolver = outletPayload.render ? outletPayload : null
				}
			})

			activeGeneration = gen
			// Everything resolved synchronously: commit the whole set at once.
			if (gen.pending === 0) commitGeneration(gen)
		}

		function settleOutlet(gen, name, payload, comp) {
			// Superseded by another navigation, or the route was skipped.
			if (gen.token !== navToken || gen.skipped || activeGeneration !== gen) return
			if (comp === SKIP) {
				gen.skipped = true
				discardGeneration(gen)
				loop(gen.routeIndex + 1)
				return
			}
			var slot = gen.slots[name]
			slot.component = normalizeComponent(comp)
			slot.resolver = payload.render ? payload : null
			gen.pending--
			// The last outstanding outlet unlocks the coordinated commit.
			if (gen.pending === 0) commitGeneration(gen)
		}

		function failGeneration(gen, e) {
			if (gen.token !== navToken || activeGeneration !== gen) return
			discardGeneration(gen)
			console.error(e)
			// Nothing is on screen yet (initial load): fall back like the
			// legacy router. Once a group is committed, a failed navigation
			// keeps that whole previous group in place instead of swapping
			// any outlet to a different page.
			if (currentGeneration == null && gen.path !== fallbackRoute) {
				route.set(fallbackRoute, null, {replace: true})
			}
		}
	}

	function fireAsync() {
		if (!scheduled) {
			scheduled = true
			// TODO: just do `mountRedraw.redraw()` here and elide the timer
			// dependency. Note that this will muck with tests a *lot*, so it's
			// not as easy of a change as it sounds.
			setTimeout(resolveRoute)
		}
	}

	function route(root, defaultRoute, routes) {
		var outletName = DEFAULT_OUTLET
		// Named-outlet form: `m.route({name: "aside", dom: element}, ...)`.
		if (root && typeof root === "object" && root.nodeType == null && root.dom != null) {
			outletName = root.name != null ? String(root.name) : DEFAULT_OUTLET
			root = root.dom
		}
		if (!root) throw new TypeError("DOM element being rendered to does not exist.")

		compiled = Object.keys(routes).map(function(route) {
			if (route[0] !== "/") throw new SyntaxError("Routes must start with a '/'.")
			if ((/:([^\/\.-]+)(\.{3})?:/).test(route)) {
				throw new SyntaxError("Route parameter names must be separated with either '/', '.', or '-'.")
			}
			return {
				route: route,
				component: routes[route],
				check: compileTemplate(route),
			}
		})
		fallbackRoute = defaultRoute
		if (defaultRoute != null) {
			var defaultData = parsePathname(defaultRoute)

			if (!compiled.some(function(i) { return i.check(defaultData) })) {
				throw new ReferenceError("Default route doesn't match any known routes.")
			}
		}

		var existing = findOutlet(outletName)
		if (existing != null) {
			if (existing.root != null && existing.dom !== root) {
				// Re-registering onto another element: tear the old root down
				// first; its `onremove` drops the old registration.
				mountRedraw.mount(existing.dom, null)
				existing = null
			}
		}
		if (existing == null) outlets.push({name: outletName, dom: root, root: null})
		else existing.dom = root

		if (!listening) {
			$window.addEventListener("popstate", fireAsync, false)
			listening = true
		}

		ready = true

		if (currentGeneration != null) {
			// A navigation was already committed by another mount root: attach
			// this one to the same generation instead of resolving again, so
			// the existing outlets' components are not recreated.
			var outlet = findOutlet(outletName)
			if (outlet != null && outlet.root == null &&
				Object.prototype.hasOwnProperty.call(currentGeneration.slots, outletName)) {
				outlet.root = makeOutletRoot(outletName)
				mountRedraw.mount(outlet.dom, outlet.root)
			}
		}
		else if (activeGeneration == null) {
			// The outlet roots are mounted when the route is first resolved.
			resolveRoute()
		}
		// Otherwise a navigation is already in flight: its commit will pick
		// up the newly registered outlet.
	}
	route.set = function(path, data, options) {
		// While a navigation is still preparing, it has produced no views yet,
		// so replacing the URL avoids piling up dead history entries. It also
		// cancels the in-flight generation: any late `onmatch` result must be
		// ignored, including redirects issued from inside `onmatch`.
		if (activeGeneration != null) {
			options = options || {}
			options.replace = true
			activeGeneration = null
		}

		path = buildPathname(path, data)
		if (ready) {
			fireAsync()
			var state = options ? options.state : null
			var title = options ? options.title : null
			if (options && options.replace) $window.history.replaceState(state, title, route.prefix + path)
			else $window.history.pushState(state, title, route.prefix + path)
		}
		else {
			$window.location.href = route.prefix + path
		}
	}
	route.get = function() {return currentPath}
	route.prefix = "#!"
	route.Link = {
		view: function(vnode) {
			// Omit the used parameters from the rendered element - they are
			// internal. Also, censor the various lifecycle methods.
			//
			// We don't strip the other parameters because for convenience we
			// let them be specified in the selector as well.
			var child = hyperscript(
				vnode.attrs.selector || "a",
				censor(vnode.attrs, ["options", "params", "selector", "onclick"]),
				vnode.children
			)
			var options, onclick, href

			// Let's provide a *right* way to disable a route link, rather than
			// letting people screw up accessibility on accident.
			//
			// The attribute is coerced so users don't get surprised over
			// `disabled: 0` resulting in a button that's somehow routable
			// despite being visibly disabled.
			if (child.attrs.disabled = Boolean(child.attrs.disabled)) {
				child.attrs.href = null
				child.attrs["aria-disabled"] = "true"
				// If you *really* do want add `onclick` on a disabled link, use
				// an `oncreate` hook to add it.
			} else {
				options = vnode.attrs.options
				onclick = vnode.attrs.onclick
				// Easier to build it now to keep it isomorphic.
				href = buildPathname(child.attrs.href, vnode.attrs.params)
				child.attrs.href = route.prefix + href
				child.attrs.onclick = function(e) {
					var result
					if (typeof onclick === "function") {
						result = onclick.call(e.currentTarget, e)
					} else if (onclick == null || typeof onclick !== "object") {
						// do nothing
					} else if (typeof onclick.handleEvent === "function") {
						onclick.handleEvent(e)
					}

					// Adapted from React Router's implementation:
					// https://github.com/ReactTraining/react-router/blob/520a0acd48ae1b066eb0b07d6d4d1790a1d02482/packages/react-router-dom/modules/Link.js
					//
					// Try to be flexible and intuitive in how we handle links.
					// Fun fact: links aren't as obvious to get right as you
					// would expect. There's a lot more valid ways to click a
					// link than this, and one might want to not simply click a
					// link, but right click or command-click it to copy the
					// link target, etc. Nope, this isn't just for blind people.
					if (
						// Skip if `onclick` prevented default
						result !== false && !e.defaultPrevented &&
						// Ignore everything but left clicks
						(e.button === 0 || e.which === 0 || e.which === 1) &&
						// Let the browser handle `target=_blank`, etc.
						(!e.currentTarget.target || e.currentTarget.target === "_self") &&
						// No modifier keys
						!e.ctrlKey && !e.metaKey && !e.shiftKey && !e.altKey
					) {
						e.preventDefault()
						e.redraw = false
						route.set(href, null, options)
					}
				}
			}
			return child
		},
	}
	route.param = function(key) {
		return currentAttrs && key != null ? currentAttrs[key] : currentAttrs
	}

	return route
}
