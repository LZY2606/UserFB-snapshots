/**
 * @file Topology shared-chain editing support for L.EditToolbar.Edit.
 *
 * A topology option is an array of shared-chain groups. Each group is an array
 * of members {layer, ring, vertices}; members of a group describe the same open
 * polyline on different polygon rings (point-by-point equal or exactly
 * reversed). Editing any handle that belongs to a chain is coordinated across
 * the whole connected graph of groups, with joint geometry validation and a
 * per-session undo/redo history.
 *
 * Coordinates are treated as a planar 2D plane (CRS.Simple): x = lng, y = lat.
 * The module is loaded before EditToolbar.Edit.js and only relies on the
 * production Leaflet / Leaflet.draw objects already present.
 */
L.Edit = L.Edit || {};
L.Topology = L.Topology || {};

(function () {
	'use strict';

	var EPS = 1e-9;
	var AREA_EPS = 1e-12;

	/* ------------------------------------------------------------------ */
	/* Planar geometry helpers                                             */
	/* ------------------------------------------------------------------ */

	function xy(p) {
		return {x: p.lng, y: p.lat};
	}

	function samePt(a, b) {
		return Math.abs(a.x - b.x) <= EPS && Math.abs(a.y - b.y) <= EPS;
	}

	function cross(o, a, b) {
		return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
	}

	function onSegment(a, b, p) {
		return Math.abs(cross(a, b, p)) <= EPS &&
			p.x >= Math.min(a.x, b.x) - EPS && p.x <= Math.max(a.x, b.x) + EPS &&
			p.y >= Math.min(a.y, b.y) - EPS && p.y <= Math.max(a.y, b.y) + EPS;
	}

	// True when segments ab and cd share any point (proper crossing, endpoint
	// touch or collinear overlap).
	function segmentsIntersect(a, b, c, d) {
		var c1 = cross(a, b, c),
			c2 = cross(a, b, d),
			c3 = cross(c, d, a),
			c4 = cross(c, d, b);

		if (((c1 > EPS && c2 < -EPS) || (c1 < -EPS && c2 > EPS)) &&
			((c3 > EPS && c4 < -EPS) || (c3 < -EPS && c4 > EPS))) {
			return true;
		}
		if (Math.abs(c1) <= EPS && onSegment(a, b, c)) { return true; }
		if (Math.abs(c2) <= EPS && onSegment(a, b, d)) { return true; }
		if (Math.abs(c3) <= EPS && onSegment(c, d, a)) { return true; }
		if (Math.abs(c4) <= EPS && onSegment(c, d, b)) { return true; }
		return false;
	}

	function ringPoints(ring) {
		return ring.map(xy);
	}

	function signedArea(ring) {
		var pts = ringPoints(ring),
			area = 0,
			i, n = pts.length, p, q;
		for (i = 0; i < n; i++) {
			p = pts[i];
			q = pts[(i + 1) % n];
			area += p.x * q.y - q.x * p.y;
		}
		return area / 2;
	}

	function distinctCount(ring) {
		var pts = ringPoints(ring),
			seen = [],
			i, j, dup;
		for (i = 0; i < pts.length; i++) {
			dup = false;
			for (j = 0; j < seen.length; j++) {
				if (samePt(seen[j], pts[i])) { dup = true; break; }
			}
			if (!dup) { seen.push(pts[i]); }
		}
		return seen.length;
	}

	// Self intersection of a closed ring; the closing edge participates.
	function ringSelfIntersects(ring) {
		var p = ringPoints(ring),
			n = p.length,
			i, j;
		if (n < 3) { return true; }
		for (i = 0; i < n; i++) {
			for (j = i + 1; j < n; j++) {
				// Edges e_i = (i, i+1) and e_j = (j, j+1 mod n).
				// Adjacent edges share one ring vertex and are allowed.
				if (j === i + 1) { continue; }
				if (i === 0 && j === n - 1) { continue; }
				if (segmentsIntersect(p[i], p[(i + 1) % n], p[j], p[(j + 1) % n])) {
					return true;
				}
			}
		}
		return false;
	}

	// Point-in-ring with boundary detection. Returns 1 inside, 0 outside,
	// -1 on the boundary.
	function pointRingRelation(p, ring) {
		var pts = ringPoints(ring),
			n = pts.length,
			i, j, a, b, inside = false;

		for (i = 0, j = n - 1; i < n; j = i++) {
			a = pts[i];
			b = pts[j];
			if (segmentsIntersect(b, a, p, p)) {
				// Zero-length probe segment: equivalent to onSegment checks.
				if (onSegment(b, a, p)) { return -1; }
			}
			if (((a.y > p.y) !== (b.y > p.y)) &&
				(p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)) {
				inside = !inside;
			}
		}
		return inside ? 1 : 0;
	}

	function ringsIntersect(a, b) {
		var pa = ringPoints(a),
			pb = ringPoints(b),
			na = pa.length, nb = pb.length,
			i, j;
		for (i = 0; i < na; i++) {
			for (j = 0; j < nb; j++) {
				if (segmentsIntersect(pa[i], pa[(i + 1) % na], pb[j], pb[(j + 1) % nb])) {
					return true;
				}
			}
		}
		return false;
	}

	// A hole must lie strictly inside the outer ring: no edge contact/crossing
	// and every hole vertex strictly inside.
	function holeInsideOuter(hole, outer) {
		if (ringsIntersect(hole, outer)) { return false; }
		var hp = ringPoints(hole),
			i;
		for (i = 0; i < hp.length; i++) {
			if (pointRingRelation(hp[i], outer) !== 1) { return false; }
		}
		return true;
	}

	// Two holes must not touch, cross, overlap or contain each other.
	function holesCompatible(h1, h2) {
		if (ringsIntersect(h1, h2)) { return false; }
		var p1 = ringPoints(h1),
			p2 = ringPoints(h2),
			i;
		for (i = 0; i < p1.length; i++) {
			if (pointRingRelation(p1[i], h2) !== 0) { return false; }
		}
		for (i = 0; i < p2.length; i++) {
			if (pointRingRelation(p2[i], h1) !== 0) { return false; }
		}
		return true;
	}

	// Validate every ring of one plain Polygon (outer + holes). Returns an
	// error message or null when valid. Ring orientation is not restricted.
	function validateLayer(layer) {
		var rings = layer && layer.getLatLngs ? layer.getLatLngs() : null,
			r, i, h, k;

		if (!Array.isArray(rings) || !rings.length) {
			return 'polygon has no rings';
		}

		for (r = 0; r < rings.length; r++) {
			var ring = rings[r];
			if (!Array.isArray(ring) || ring.length < 3) {
				return 'a ring has fewer than three vertices';
			}
			if (distinctCount(ring) < 3) {
				return 'a ring has fewer than three distinct vertices';
			}
			if (Math.abs(signedArea(ring)) <= AREA_EPS) {
				return 'a ring has zero area';
			}
			if (ringSelfIntersects(ring)) {
				return 'a ring self-intersects';
			}
		}

		var outer = rings[0];
		for (h = 1; h < rings.length; h++) {
			if (!holeInsideOuter(rings[h], outer)) {
				return 'a hole is not strictly inside its outer ring';
			}
			for (k = 1; k < h; k++) {
				if (!holesCompatible(rings[h], rings[k])) {
					return 'holes overlap, touch or contain each other';
				}
			}
		}
		return null;
	}

	L.Topology.Geom = {
		EPS: EPS,
		signedArea: signedArea,
		distinctCount: distinctCount,
		ringSelfIntersects: ringSelfIntersects,
		pointRingRelation: pointRingRelation,
		ringsIntersect: ringsIntersect,
		validateLayer: validateLayer
	};

	/* ------------------------------------------------------------------ */
	/* Chain model: validated configuration + live index bookkeeping       */
	/* ------------------------------------------------------------------ */

	function ringKey(layer, ring) {
		return L.Util.stamp(layer) + '#' + ring;
	}

	function coordsEqualSeq(a, b) {
		if (a.length !== b.length) { return false; }
		for (var i = 0; i < a.length; i++) {
			if (!a[i] || !b[i] || Math.abs(a[i].lat - b[i].lat) > EPS ||
				Math.abs(a[i].lng - b[i].lng) > EPS) {
				return false;
			}
		}
		return true;
	}

	var TopologyModel = L.Class.extend({
		initialize: function (featureGroup, config) {
			this.group = featureGroup;
			this.config = Array.isArray(config) ? config : [];
			this.chains = [];
			this.groups = [];
			this._byRing = {};
			this._byLayer = {};
			this._build();
		},

		_build: function () {
			var self = this,
				config = this.config,
				seenMembers = {};

			if (!config.length) { return; }
			if (!Array.isArray(config)) {
				throw new Error('topology option must be an array of chain groups');
			}

			config.forEach(function (groupSpec, gi) {
				if (!Array.isArray(groupSpec) || groupSpec.length < 2) {
					throw new Error('topology group #' + gi + ' must contain at least two members');
				}

				var group = {id: gi, members: [], canonical: []};
				var groupRingKeys = {};

				groupSpec.forEach(function (spec, mi) {
					if (!spec || typeof spec !== 'object') {
						throw new Error('topology group #' + gi + ' member #' + mi + ' is invalid');
					}
					var layer = spec.layer;
					var ring = spec.ring;
					var vertices = spec.vertices;

					if (!layer || !(layer instanceof L.Polygon)) {
						throw new Error('topology group #' + gi + ' member #' + mi +
							': layer must be a L.Polygon');
					}
					if (!self.group || !self.group.hasLayer(layer)) {
						throw new Error('topology group #' + gi + ' member #' + mi +
							': layer is not part of the featureGroup');
					}
					if (typeof ring !== 'number' || !isFinite(ring) || ring !== Math.floor(ring) || ring < 0) {
						throw new Error('topology group #' + gi + ' member #' + mi +
							': ring must be a non-negative integer (0 = outer, 1+ = holes)');
					}

					var rings = layer._latlngs;
					if (!Array.isArray(rings) || !Array.isArray(rings[ring]) ||
						!L.LineUtil.isFlat(rings[ring])) {
						throw new Error('topology group #' + gi + ' member #' + mi +
							': ring ' + ring + ' does not exist or is not a plain ring');
					}
					var ringArr = rings[ring];
					var N = ringArr.length;

					if (!Array.isArray(vertices) || vertices.length < 2) {
						throw new Error('topology group #' + gi + ' member #' + mi +
							': vertices must be an array of at least two indices');
					}
					for (var vi = 0; vi < vertices.length; vi++) {
						var v = vertices[vi];
						if (typeof v !== 'number' || v !== Math.floor(v) || v < 0 || v >= N) {
							throw new Error('topology group #' + gi + ' member #' + mi +
								': vertex index ' + v + ' is out of range for ring ' + ring);
						}
					}
					if (new Set(vertices).size !== vertices.length) {
						throw new Error('topology group #' + gi + ' member #' + mi +
							': chain contains duplicate vertex indices');
					}

					// Contiguous cyclic arc with a single consistent direction.
					var dir = 0;
					for (var k = 0; k < vertices.length - 1; k++) {
						var d = (vertices[k + 1] - vertices[k] + N) % N;
						if (d === 1) {
							if (dir === 0) { dir = 1; }
							else if (dir !== 1) {
								throw new Error('topology group #' + gi + ' member #' + mi +
									': vertices are not a contiguous chain');
							}
						} else if (d === N - 1) {
							if (dir === 0) { dir = -1; }
							else if (dir !== -1) {
								throw new Error('topology group #' + gi + ' member #' + mi +
									': vertices are not a contiguous chain');
							}
						} else {
							throw new Error('topology group #' + gi + ' member #' + mi +
								': vertices are not a contiguous chain');
						}
					}

					var memberKey = L.Util.stamp(layer) + '@' + ring + ':' + vertices.join(',');
					if (seenMembers[memberKey]) {
						throw new Error('topology group #' + gi + ' member #' + mi +
							': duplicate chain member');
					}
					seenMembers[memberKey] = true;

					var grk = ringKey(layer, ring);
					if (groupRingKeys[grk]) {
						throw new Error('topology group #' + gi +
							': two members reference the same layer ring');
					}
					groupRingKeys[grk] = true;

					var C = {
						id: 'c' + (self.chains.length + 1),
						groupId: gi,
						layer: layer,
						ring: ring,
						spec: vertices.slice(),
						seq: vertices.slice(),
						dir: dir,
						orient: 1,
						inGroup: true,
						linked: true,
						independent: false
					};
					self.chains.push(C);
					group.members.push(C);
				});

				// All members of a group must describe the same polyline,
				// point-by-point equal or exactly reversed, same vertex count.
				var first = group.members[0];
				var n = first.seq.length;
				group.canonical = first.seq.map(function (i) {
					var p = first.layer._latlngs[first.ring][i];
					return {lat: p.lat, lng: p.lng};
				});

				group.members.forEach(function (C, mi) {
					var coords = C.seq.map(function (i) {
						return C.layer._latlngs[C.ring][i];
					});
					if (coords.length !== n) {
						throw new Error('topology group #' + gi +
							': member #' + mi + ' vertex count does not match');
					}
					var forward = true, reversed = true;
					for (var k = 0; k < n; k++) {
						if (!coordsEqualSeq([coords[k]], [group.canonical[k]])) { forward = false; }
						if (!coordsEqualSeq([coords[k]], [group.canonical[n - 1 - k]])) { reversed = false; }
					}
					if (!forward && !reversed) {
						throw new Error('topology group #' + gi +
							': initial chain polylines do not match (must be identical or fully reversed)');
					}
					C.orient = forward ? 1 : -1;
				});

				self.groups[gi] = group;
			});

			this.rebuildGraph();
		},

		rebuildGraph: function () {
			var self = this;
			this._byRing = {};
			this._byLayer = {};
			this.chains.forEach(function (C) {
				if (!C.inGroup || !C.linked) { return; }
				var rk = ringKey(C.layer, C.ring);
				(this._byRing[rk] = this._byRing[rk] || []).push(C);
				var lk = L.Util.stamp(C.layer);
				(this._byLayer[lk] = this._byLayer[lk] || []).push(C);
			}, this);
		},

		chainsOnRing: function (layer, ring) {
			return this._byRing[ringKey(layer, ring)] || [];
		},

		chainsOfLayer: function (layer) {
			return this._byLayer[L.Util.stamp(layer)] || [];
		},

		allChainsOfLayer: function (layer) {
			var id = L.Util.stamp(layer);
			return this.chains.filter(function (C) { return L.Util.stamp(C.layer) === id; });
		},

		// Current spec-order coordinates of a chain.
		coordsOf: function (C) {
			var ring = C.layer._latlngs[C.ring];
			return C.seq.map(function (i) { return ring[i]; });
		},

		// Refresh a group's canonical sequence from its first active member.
		refreshCanonical: function (g) {
			var first = g.members[0];
			if (first.inGroup && first.linked) {
				g.canonical = this.coordsOf(first).map(function (p) {
					return {lat: p.lat, lng: p.lng};
				});
			}
		}
	});

	L.Topology.Model = TopologyModel;

	/* ------------------------------------------------------------------ */
	/* Editing session: gestures, propagation, validation, history        */
	/* ------------------------------------------------------------------ */

	function mapIndexForSplice(k, d) {
		if (k < d.start) { return k; }
		if (k < d.start + d.del) { return null; }
		return k + (d.ins - d.del);
	}

	var TopologySession = L.Class.extend({
		initialize: function (editHandler, model) {
			this._edit = editHandler;
			this._map = editHandler._map;
			this.group = editHandler._featureGroup;
			this.model = model;

			this._undo = [];
			this._redo = [];
			this._known = new Map();

			this._destroyed = false;
			this._gesture = null;
			this._start = null;
			this._pending = [];
			this._affectedLayers = new Set();
			this._affectedChains = new Set();
			this._structDone = new Set();
			this._errorTimer = null;
			this.lastError = null;
		},

		attach: function () {
			var self = this;
			this.group.on('layeradd', this._onGroupLayerAdd, this)
				.on('layerremove', this._onGroupLayerRemove, this);
			this.group.eachLayer(function (layer) {
				self._known.set(L.Util.stamp(layer), layer);
			});
		},

		destroy: function () {
			this._destroyed = true;
			this.group.off('layeradd', this._onGroupLayerAdd, this)
				.off('layerremove', this._onGroupLayerRemove, this);
			if (this._errorTimer) { clearTimeout(this._errorTimer); this._errorTimer = null; }
			this._undo = [];
			this._redo = [];
			this._gesture = null;
			this._start = null;
			this._pending = [];
			this._affectedLayers = new Set();
			this._affectedChains = new Set();
			this._structDone = new Set();
			var self = this;
			this.group.eachLayer(function (layer) {
				if (layer.editing) { layer.editing._topoSession = null; }
			});
		},

		knownLayers: function () {
			return this._known;
		},

		undo: function () {
			if (this._destroyed || !this._undo.length) { return false; }
			var current = this.captureState();
			this._redo.push(current);
			var prev = this._undo.pop();
			this.applyState(prev);
			return true;
		},

		redo: function () {
			if (this._destroyed || !this._redo.length) { return false; }
			var current = this.captureState();
			this._undo.push(current);
			var next = this._redo.pop();
			this.applyState(next);
			return true;
		},

		canUndo: function () { return this._undo.length > 0; },
		canRedo: function () { return this._redo.length > 0; },

		/* ---------------- state snapshots / restore ---------------- */

		captureState: function () {
			var st = {
				coords: new Map(),
				edited: new Map(),
				seqs: new Map(),
				layers: new Map()
			};
			var self = this;
			this.group.eachLayer(function (layer) {
				if (layer instanceof L.Polyline) {
					var id = L.Util.stamp(layer);
					st.layers.set(id, layer);
					st.coords.set(id, L.LatLngUtil.cloneLatLngs(layer.getLatLngs()));
					st.edited.set(id, !!layer.edited);
				}
			});
			this.model.chains.forEach(function (C) {
				st.seqs.set(C.id, C.seq.slice());
			});
			return st;
		},

		applyState: function (st) {
			var self = this;
			st.layers.forEach(function (layer, id) {
				if (st.coords.has(id) && layer instanceof L.Polyline) {
					layer.setLatLngs(L.LatLngUtil.cloneLatLngs(st.coords.get(id)));
					layer.edited = st.edited.get(id) || false;
					self._refreshHandles(layer);
				}
			});
			this.model.chains.forEach(function (C) {
				var s = st.seqs.get(C.id);
				if (s) { C.seq = s.slice(); }
			});
			this.model.rebuildGraph();
		},

		// In-place restore for drag-only rejection (keeps marker identities).
		restoreInPlace: function (st) {
			var self = this;
			st.layers.forEach(function (layer, id) {
				var savedRings = st.coords.get(id);
				if (!savedRings || !(layer instanceof L.Polyline) || !layer._latlngs) { return; }
				for (var r = 0; r < savedRings.length && r < layer._latlngs.length; r++) {
					var saved = savedRings[r], cur = layer._latlngs[r];
					if (!Array.isArray(cur) || cur.length !== saved.length) {
						// Structure differs: fall back to full restore.
						layer.setLatLngs(L.LatLngUtil.cloneLatLngs(savedRings));
						self._refreshHandles(layer);
						return;
					}
					for (var i = 0; i < saved.length; i++) {
						cur[i].lat = saved[i].lat;
						cur[i].lng = saved[i].lng;
					}
				}
				layer.edited = st.edited.get(id) || false;
				this._resyncMarkers(layer);
				if (layer.redraw) { layer.redraw(); }
			}, this);
			this.model.chains.forEach(function (C) {
				var s = st.seqs.get(C.id);
				if (s) { C.seq = s.slice(); }
			});
			this.model.rebuildGraph();
		},

		_refreshHandles: function (layer) {
			var ed = layer.editing;
			if (!ed || !ed._verticesHandlers) { return; }
			ed._verticesHandlers.forEach(function (h) {
				var r = h._ringIndex || 0;
				if (layer._latlngs && layer._latlngs[r]) { h._latlngs = layer._latlngs[r]; }
				if (h._markerGroup && h.updateMarkers) { h.updateMarkers(); }
			});
		},

		_resyncMarkers: function (layer) {
			var ed = layer.editing;
			if (!ed || !ed._verticesHandlers) { return; }
			ed._verticesHandlers.forEach(function (h) {
				if (!h._markers) { return; }
				var ring = layer._latlngs ? layer._latlngs[h._ringIndex || 0] : null;
				h._markers.forEach(function (mk) {
					var ri = mk._index;
					if (ring && ring[ri]) { mk.setLatLng(ring[ri]); }
				});
				h._markers.forEach(function (mk) {
					try {
						if (mk._middleLeft && mk._prev) {
							mk._middleLeft.setLatLng(h._getMiddleLatLng(mk._prev, mk));
						}
						if (mk._middleRight && mk._next) {
							mk._middleRight.setLatLng(h._getMiddleLatLng(mk, mk._next));
						}
					} catch (err) { /* handle links may be mid-update */ }
				});
			});
		},

		_handlerFor: function (layer, ring) {
			var ed = layer.editing;
			if (!ed || !ed._verticesHandlers || !ed._verticesHandlers.length) { return null; }
			for (var i = 0; i < ed._verticesHandlers.length; i++) {
				if ((ed._verticesHandlers[i]._ringIndex || 0) === ring) {
					return ed._verticesHandlers[i];
				}
			}
			return ed._verticesHandlers[0];
		},

		/* ---------------- Edit.Poly hook entry points ---------------- */

		onDragStart: function (h, marker) {
			if (this._destroyed) { return; }
			this._gesture = {kind: 'drag', h: h, marker: marker};
			this._start = this.captureState();
			this._pending = [];
			this._affectedLayers = new Set([h._poly]);
			this._affectedChains = new Set();
			this._structDone = new Set();
		},

		_ensureTx: function (h) {
			if (this._start) { return; }
			this._gesture = {kind: 'click', h: h};
			this._start = this.captureState();
			this._pending = [];
			this._affectedLayers = new Set([h._poly]);
			this._affectedChains = new Set();
			this._structDone = new Set();
		},

		onRingSpliceBefore: function (h /*, args */) {
			if (this._destroyed) { return; }
			this._ensureTx(h);
		},

		onRingSpliceAfter: function (h, args) {
			if (this._destroyed || !this._start) { return; }
			var desc = {
				ringLayer: h._poly,
				ring: h._ringIndex || 0,
				start: args[0] | 0,
				del: args[1] | 0,
				ins: Math.max(0, args.length - 2)
			};
			this._pending.push(desc);
			var changes = this._remapRing(h._poly, desc);
			changes.forEach(function (ch) { this._affectedChains.add(ch.C); }, this);
			this._propagateStructural(changes);
		},

		onDrag: function (h, e) {
			if (this._destroyed || !this._start) { return; }
			var marker = (e && e.target) || (this._gesture && this._gesture.marker);
			if (!marker) { return; }
			var layer = h._poly,
				ring = h._ringIndex || 0,
				ringArr = layer._latlngs[ring],
				idx = typeof marker._index === 'number' ? marker._index : -1;
			if (idx < 0 || !ringArr || !ringArr[idx]) { return; }
			var coord = ringArr[idx];
			this._affectedLayers.add(layer);
			this._propagateMove(layer, ring, idx, coord);
		},

		// Called from PolyVerticesEdit._fireEdit (dragend / click commit).
		onCommit: function (h) {
			if (this._destroyed) { return this._nativeFire(h); }
			if (!this._start) { return this._nativeFire(h); }

			var reason = null;
			try {
				var chainTouched = this._affectedChains.size > 0;
				var sourceIsMember = this.model.allChainsOfLayer(h._poly).length > 0;
				if (chainTouched || sourceIsMember) {
					reason = this._validateCandidate();
				}
				if (reason) {
					this.lastError = reason;
					this._rollback(reason);
				} else {
					this._accept(h);
					this.lastError = null;
				}
			} catch (err) {
				this.lastError = (err && err.message) || String(err);
				this._rollback(this.lastError);
			} finally {
				this._gesture = null;
				this._start = null;
				this._pending = [];
				this._affectedLayers = new Set();
				this._affectedChains = new Set();
				this._structDone = new Set();
			}
		},

		_nativeFire: function (h) {
			h._poly.edited = true;
			h._poly.fire('edit');
			if (h._poly._map) {
				h._poly._map.fire(L.Draw.Event.EDITVERTEX, {layers: h._markerGroup, poly: h._poly});
			}
		},

		onRevert: function () {
			// Full session revert (Cancel / revertLayers): geometry is back to
			// the first-entry backup, so rebuild the chain model from config.
			// A configured layer may still be detached after a lifecycle
			// remove; in the Cancel flow the session is destroyed right
			// afterwards, so fall back to resetting index bookkeeping.
			this._undo = [];
			this._redo = [];
			this._gesture = null;
			this._start = null;
			this._pending = [];
			var self = this;
			try {
				this.model = new TopologyModel(this.group, this._edit.options.topology);
			} catch (e) {
				this.model.chains.forEach(function (C) { C.seq = C.spec.slice(); });
				this.model.rebuildGraph();
			}
			this.group.eachLayer(function (layer) { self._refreshHandles(layer); });
		},

		/* ---------------- propagation: coordinate drags ---------------- */

		_propagateMove: function (srcLayer, srcRing, srcIndex, coord) {
			var self = this;
			var queue = [];
			var seen = new Set();

			this.model.chainsOnRing(srcLayer, srcRing).forEach(function (C) {
				var p = C.seq.indexOf(srcIndex);
				if (p >= 0) {
					queue.push({C: C, pos: p});
					self._affectedChains.add(C);
				}
			});

			while (queue.length) {
				var item = queue.shift();
				var C = item.C;
				var key = C.id + ':' + item.pos;
				if (seen.has(key)) { continue; }
				seen.add(key);

				var g = this.model.groups[C.groupId];
				if (!g) { continue; }
				var n = C.seq.length;

				g.members.forEach(function (M) {
					if (M === C || !M.inGroup || !M.linked) { return; }
					var kc = C.orient === 1 ? item.pos : n - 1 - item.pos;
					var mp = M.orient === 1 ? kc : n - 1 - kc;
					var ri = M.seq[mp];
					if (ri == null) { return; }
					var mring = M.layer._latlngs[M.ring];
					var target = mring && mring[ri];
					if (!target) { return; }

					L.extend(target, {lat: coord.lat, lng: coord.lng});
					self._syncMarker(M, ri, target);
					if (M.layer._bounds) {
						M.layer._bounds._southWest = L.latLng(Infinity, Infinity);
						M.layer._bounds._northEast = L.latLng(-Infinity, -Infinity);
					}
					M.layer.redraw();
					self._affectedLayers.add(M.layer);
					self._affectedChains.add(M);

					self.model.chainsOnRing(M.layer, M.ring).forEach(function (C2) {
						var p2 = C2.seq.indexOf(ri);
						if (p2 >= 0) { queue.push({C: C2, pos: p2}); }
					});
				});
			}
		},

		_syncMarker: function (M, ringIndex, coord) {
			var hM = this._handlerFor(M.layer, M.ring);
			if (!hM || !hM._markers) { return; }
			var mk = null, i;
			for (i = 0; i < hM._markers.length; i++) {
				if (hM._markers[i]._index === ringIndex) { mk = hM._markers[i]; break; }
			}
			if (!mk) { return; }
			mk.setLatLng(coord);
			try {
				if (mk._middleLeft && mk._prev) {
					mk._middleLeft.setLatLng(hM._getMiddleLatLng(mk._prev, mk));
				}
				if (mk._middleRight && mk._next) {
					mk._middleRight.setLatLng(hM._getMiddleLatLng(mk, mk._next));
				}
			} catch (err) { /* ignore transient link state */ }
		},

		/* ---------------- propagation: insert / delete splices ---------------- */

		// Remap every chain seq on one ring for a splice that already happened
		// on that ring. Returns structural changes for chains whose own vertex
		// count changed (insert on a chain edge / delete of a chain vertex).
		_remapRing: function (layer, desc) {
			var changes = [];
			var chains = this.model.chainsOnRing(layer, desc.ring);
			var ring = layer._latlngs[desc.ring];
			var curLen = ring ? ring.length : 0;
			var nOld = curLen - desc.ins + desc.del;

			chains.forEach(function (C) {
				var oldSeq = C.seq.slice();
				var mapped = oldSeq.map(function (k) { return mapIndexForSplice(k, desc); });

				if (desc.del > 0) {
					var lostPos = -1;
					var kept = [];
					for (var i = 0; i < oldSeq.length; i++) {
						if (mapped[i] === null) {
							lostPos = i;
						} else {
							kept.push(mapped[i]);
						}
					}
					C.seq = kept;
					if (lostPos >= 0) {
						changes.push({C: C, kind: 'delete', pos: lostPos});
					}
				}

				if (desc.ins > 0) {
					var a = (desc.start - 1 + nOld) % nOld;
					var b = desc.start;
					var found = -1;
					for (var k = 0; k < oldSeq.length - 1; k++) {
						if ((oldSeq[k] === a && oldSeq[k + 1] === b) ||
							(oldSeq[k] === b && oldSeq[k + 1] === a)) {
							found = k;
							break;
						}
					}
					C.seq = mapped.filter(function (x) { return x !== null; });
					if (found >= 0) {
						C.seq.splice(found + 1, 0, desc.start);
						changes.push({C: C, kind: 'insert', pos: found + 1});
					}
				}

				if (desc.del === 0 && desc.ins === 0) {
					C.seq = mapped;
				}
			}, this);

			return changes;
		},

		_propagateStructural: function (initialChanges) {
			var self = this;
			var queue = initialChanges.slice();

			initialChanges.forEach(function (ch) { this._structDone.add(ch.C.id); }, this);

			while (queue.length) {
				var ch = queue.shift();
				var C = ch.C;
				var g = this.model.groups[C.groupId];
				if (!g) { continue; }

				g.members.forEach(function (M) {
					if (M === C || !M.inGroup || !M.linked || self._structDone.has(M.id)) { return; }
					var mirrored = self._mirrorSplice(C, M, ch);
					if (!mirrored) { return; }
					self._structDone.add(M.id);
					self._affectedLayers.add(M.layer);

					var newChanges = self._remapRing(M.layer, mirrored.desc);
					newChanges.forEach(function (nc) {
						self._affectedChains.add(nc.C);
						if (!self._structDone.has(nc.C.id)) { queue.push(nc); }
					});

					M.layer.redraw();
					var hM = self._handlerFor(M.layer, M.ring);
					if (hM && hM.updateMarkers) { hM.updateMarkers(); }
				});
			}
		},

		// Apply the equivalent insert/delete to a peer member ring, returning
		// the splice descriptor (the ring splice itself is performed here).
		_mirrorSplice: function (C, M, ch) {
			var ring = M.layer._latlngs[M.ring];
			if (!ring) { return null; }

			if (ch.kind === 'insert') {
				var nNew = C.seq.length;
				var kc = C.orient === 1 ? ch.pos : nNew - 1 - ch.pos;
				var pM = M.orient === 1 ? kc : nNew - 1 - kc;
				if (pM < 1 || pM > M.seq.length) { return null; }
				var at = M.dir === 1 ? M.seq[pM] : M.seq[pM - 1];
				var srcRing = C.layer._latlngs[C.ring];
				var srcPt = srcRing[C.seq[ch.pos]];
				if (at == null || !srcPt) { return null; }
				ring.splice(at, 0, L.latLng(srcPt.lat, srcPt.lng));
				return {desc: {ring: M.ring, start: at, del: 0, ins: 1}};
			}

			// delete
			var nOld = C.seq.length + 1;
			var kcDel = C.orient === 1 ? ch.pos : nOld - 1 - ch.pos;
			var pDel = M.orient === 1 ? kcDel : nOld - 1 - kcDel;
			if (pDel < 0 || pDel >= M.seq.length) { return null; }
			var atDel = M.seq[pDel];
			if (atDel == null || !ring[atDel]) { return null; }
			ring.splice(atDel, 1);
			return {desc: {ring: M.ring, start: atDel, del: 1, ins: 0}};
		},

		/* ---------------- joint validation / commit / rollback ---------------- */

		_validateCandidate: function () {
			var reason = null;
			var layers = [];
			this._affectedLayers.forEach(function (layer) {
				if (layer && layers.indexOf(layer) === -1) { layers.push(layer); }
			});
			for (var i = 0; i < layers.length; i++) {
				reason = L.Topology.Geom.validateLayer(layers[i]);
				if (reason) { return reason; }
			}

			var checkedGroups = new Set();
			var self = this;
			this._affectedChains.forEach(function (C) {
				if (checkedGroups.has(C.groupId)) { return; }
				checkedGroups.add(C.groupId);
				var g = self.model.groups[C.groupId];
				if (!g) { return; }
				var n = null;
				g.members.forEach(function (M) {
					if (!M.inGroup || !M.linked) { return; }
					if (M.seq.length < 2) {
						reason = 'a shared chain must keep at least two vertices';
					}
					if (n === null) { n = M.seq.length; }
					else if (M.seq.length !== n) {
						reason = 'shared chain members must keep the same vertex count';
					}
				});
			});
			return reason;
		},

		_accept: function (h) {
			this._undo.push(this._start);
			this._redo.length = 0;

			var layers = new Set(this._affectedLayers);
			layers.add(h._poly);
			layers.forEach(function (layer) {
				layer.edited = true;
				layer.fire('edit');
			});

			var map = h._poly._map || this._map;
			if (map) {
				map.fire(L.Draw.Event.EDITVERTEX, {
					layers: h._markerGroup,
					poly: h._poly,
					topology: true
				});
			}

			// Keep canonical sequences fresh for later re-attach checks.
			this.model.groups.forEach(function (g) { this.model.refreshCanonical(g); }, this);
		},

		_rollback: function (reason) {
			var dragOnly = this._gesture && this._gesture.kind === 'drag' &&
				this._pending.length === 0;
			if (dragOnly) {
				this.restoreInPlace(this._start);
			} else {
				this.applyState(this._start);
			}
			this._flashError(reason);
		},

		_flashError: function (reason) {
			var self = this;
			try {
				var map = this._map;
				var tooltip = map && map._editTooltip;
				if (tooltip && L.drawLocal && L.drawLocal.draw && L.drawLocal.draw.handlers &&
					L.drawLocal.draw.handlers.polyline) {
					tooltip.updateContent({
						text: L.drawLocal.draw.handlers.polyline.error,
						subtext: reason || ''
					});
				}
				if (this._errorTimer) { clearTimeout(this._errorTimer); }
				this._errorTimer = setTimeout(function () {
					if (tooltip) {
						tooltip.updateContent({
							text: L.drawLocal.edit.handlers.edit.tooltip.text,
							subtext: L.drawLocal.edit.handlers.edit.tooltip.subtext
						});
					}
					self._errorTimer = null;
				}, 1000);
			} catch (err) { /* feedback is best-effort */ }
		},

		/* ---------------- featureGroup membership lifecycle ---------------- */

		_onGroupLayerAdd: function (e) {
			if (this._destroyed) { return; }
			var layer = e.layer;
			this._known.set(L.Util.stamp(layer), layer);
			var self = this;
			this.model.allChainsOfLayer(layer).forEach(function (C) {
				if (C.inGroup) { return; }
				self._reattachChain(C);
			});
			this.model.rebuildGraph();
		},

		_onGroupLayerRemove: function (e) {
			if (this._destroyed) { return; }
			var layer = e.layer;
			this._known.set(L.Util.stamp(layer), layer);

			// Abort the unfinished gesture and restore its live preview.
			if (this._start) {
				var dragOnly = this._gesture && this._gesture.kind === 'drag' &&
					this._pending.length === 0;
				if (dragOnly) { this.restoreInPlace(this._start); }
				else { this.applyState(this._start); }
			}

			// Previously accepted coordinates become the new undo baseline;
			// history is cleared and the removed layer stops participating.
			this._undo = [];
			this._redo = [];
			this._gesture = null;
			this._start = null;
			this._pending = [];
			this._affectedLayers = new Set();
			this._affectedChains = new Set();
			this._structDone = new Set();

			this.model.allChainsOfLayer(layer).forEach(function (C) {
				C.inGroup = false;
				C.linked = false;
			});
			this.model.rebuildGraph();
		},

		// Re-check a returning member against the chain identity maintained
		// by the session. Only a same-length, same/reversed polyline restores
		// association; otherwise the member stays independent for the session.
		_reattachChain: function (C) {
			C.inGroup = true;
			if (C.independent) {
				C.linked = false;
				return;
			}
			var ring = C.layer._latlngs && C.layer._latlngs[C.ring];
			var g = this.model.groups[C.groupId];
			var ref = g ? g.canonical : null;
			if (!ring || !ref || !ref.length) {
				C.linked = false;
				C.independent = true;
				return;
			}
			var match = this._findArcMatch(ring, ref);
			if (match) {
				C.seq = match.seq;
				C.dir = match.dir;
				C.orient = match.orient;
				C.linked = true;
			} else {
				C.linked = false;
				C.independent = true;
			}
		},

		// Find a cyclic contiguous arc of ring whose ordered coordinates match
		// ref either forward or reversed. Returns ring indices in spec order.
		_findArcMatch: function (ring, ref) {
			var n = ref.length,
				N = ring.length,
				s, d, k, seq, coords, forward, reversed;
			if (n > N || n < 2) { return null; }

			for (s = 0; s < N; s++) {
				for (d = 1; d >= -1; d -= 2) {
					seq = [];
					coords = [];
					for (k = 0; k < n; k++) {
						var idx = ((s + d * k) % N + N) % N;
						seq.push(idx);
						coords.push(ring[idx]);
					}
					forward = true;
					reversed = true;
					for (k = 0; k < n; k++) {
						if (Math.abs(coords[k].lat - ref[k].lat) > EPS ||
							Math.abs(coords[k].lng - ref[k].lng) > EPS) {
							forward = false;
						}
						if (Math.abs(coords[k].lat - ref[n - 1 - k].lat) > EPS ||
							Math.abs(coords[k].lng - ref[n - 1 - k].lng) > EPS) {
							reversed = false;
						}
					}
					if (forward) { return {seq: seq, dir: d, orient: 1}; }
					if (reversed) { return {seq: seq, dir: d, orient: -1}; }
				}
			}
			return null;
		}
	});

	L.Edit.TopologySession = TopologySession;

	L.Edit.TopologySession.create = function (editHandler, config, cachedModel) {
		var model = cachedModel || new TopologyModel(editHandler._featureGroup, config);
		return new TopologySession(editHandler, model);
	};
})();
