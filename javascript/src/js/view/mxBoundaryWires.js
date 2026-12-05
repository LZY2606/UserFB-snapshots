/**
 * Copyright (c) 2006-2017, JGraph Ltd
 * Copyright (c) 2006-2017, Gaudenz Alder
 */
/**
 * Class: mxBoundaryWires
 *
 * Displays cross-container logical edges as a chain of real boundary
 * interfaces (relay ports) and container-local segment edges. A logical
 * edge uses the existing port convention: ports are child vertices with
 * relative geometries, the edge stores the port IDs in its
 * <mxConstants.STYLE_SOURCE_PORT> and <mxConstants.STYLE_TARGET_PORT>
 * style keys and the actual terminals are the direct parents of the
 * ports.
 *
 * When <add> is called for a logical edge, the edge itself is hidden
 * (its object, ID and value are not modified) and the given world
 * coordinate route is materialized as relay ports on every crossed
 * container boundary plus one segment edge per container interval.
 * Adjacent segments are joined through the same relay port by storing
 * the relay ID in the segment's sourcePort/targetPort style, so the
 * relay states participate in the terminal port computation of
 * <mxGraphView>. Segment parents reflect the container that owns the
 * interval (or the default layer if there is no containing vertex) and
 * are exempt from the terminal LCA rule of
 * <mxGraphModel.updateEdgeParent>.
 *
 * <transfer> re-attaches logical ports to new parents and re-routes all
 * affected logical edges in a single transaction, reusing existing
 * relays and segments whose boundary keys are still present in the new
 * routes. All identity relations are stored in cell styles and
 * geometries so they are persisted by <mxCodec>; <restore> rebuilds the
 * runtime associations after a decode without adding history and
 * without relying on in-memory maps.
 *
 * Example:
 *
 * (code)
 * var wires = new mxBoundaryWires(graph);
 * wires.add(edge, [new mxPoint(150, 130), new mxPoint(250, 130), new mxPoint(450, 130)]);
 * var info = wires.inspect(edge);
 * (end)
 *
 * Constructor: mxBoundaryWires
 *
 * Constructs a new boundary wire manager for the given <mxGraph> and
 * installs the model hook that keeps derived segment parents in place.
 */
function mxBoundaryWires(graph)
{
	this.graph = graph;
	this.installModelHook();
};

/**
 * Variable: graph
 *
 * Holds the <mxGraph> this manager is bound to.
 */
mxBoundaryWires.prototype.graph = null;

/**
 * Variable: EPS
 *
 * Tolerance used for boundary and endpoint comparisons in model
 * coordinates.
 */
mxBoundaryWires.EPS = 1e-9;

/**
 * Variable: ENDPOINT_TOLERANCE
 *
 * Tolerance used when matching route endpoints against port centers.
 */
mxBoundaryWires.ENDPOINT_TOLERANCE = 1e-6;

/**
 * Variable: RELAY_SIZE
 *
 * Width and height of the generated relay ports.
 */
mxBoundaryWires.RELAY_SIZE = 10;

/**
 * Function: getStyleValue
 *
 * Returns the value for the given key in the string style of the given
 * cell, or null if the key is not present.
 */
mxBoundaryWires.getStyleValue = function(cell, key)
{
	var style = (cell != null) ? cell.style : null;

	if (typeof(style) == 'string')
	{
		var pairs = style.split(';');

		for (var i = 0; i < pairs.length; i++)
		{
			var idx = pairs[i].indexOf('=');

			if (idx > 0 && pairs[i].substring(0, idx) == key)
			{
				return pairs[i].substring(idx + 1);
			}
		}
	}

	return null;
};

/**
 * Function: getBoundaryMarker
 *
 * Returns the boundary wire role of the given cell (logical, relay or
 * segment), or null if the cell is not part of a boundary wire.
 */
mxBoundaryWires.getBoundaryMarker = function(cell)
{
	return mxBoundaryWires.getStyleValue(cell, 'boundaryWire');
};

/**
 * Function: installModelHook
 *
 * Installs the <mxGraphModel.updateEdgeParent> exception that keeps the
 * parents of derived segment edges at their interval owners. The hook
 * only applies to cells whose style carries the boundaryWire=segment
 * marker, all other edges keep the default terminal LCA behavior.
 */
mxBoundaryWires.prototype.installModelHook = function()
{
	var model = this.graph.getModel();

	if (model.mxBoundaryWiresHook == null)
	{
		model.mxBoundaryWiresHook = true;
		var previous = model.updateEdgeParent;

		model.updateEdgeParent = function(edge, root)
		{
			// Derived boundary wire segments keep the parent that was
			// assigned from the interval owner by mxBoundaryWires.
			if (mxBoundaryWires.getBoundaryMarker(edge) == 'segment')
			{
				return;
			}

			return previous.apply(this, arguments);
		};
	}
};

/**
 * Function: restore
 *
 * Rebuilds the runtime associations between logical edges, relay ports
 * and segment edges from the model, eg. after the model was decoded
 * using <mxCodec>. Existing cells are claimed via their persisted
 * boundaryWire styles, so no cell is duplicated or assigned a new ID
 * and no history entry is produced. Returns this manager.
 */
mxBoundaryWires.prototype.restore = function()
{
	this.installModelHook();

	// Touches all managed cells so that inconsistent leftovers fail early
	this.collect();

	return this;
};

/**
 * Function: isContainer
 *
 * Returns true if the given cell is a boundary container, that is, a
 * vertex with a non-relative geometry.
 */
mxBoundaryWires.prototype.isContainer = function(cell)
{
	var model = this.graph.getModel();

	return cell != null && model.isVertex(cell) && cell != model.getRoot() &&
		cell.geometry != null && !cell.geometry.relative;
};

/**
 * Function: getContainers
 *
 * Returns all boundary containers in the model.
 */
mxBoundaryWires.prototype.getContainers = function()
{
	var model = this.graph.getModel();
	var result = [];

	var visit = mxUtils.bind(this, function(parent)
	{
		for (var i = 0; i < model.getChildCount(parent); i++)
		{
			var child = model.getChildAt(parent, i);

			if (this.isContainer(child))
			{
				result.push(child);
			}

			visit(child);
		}
	});

	visit(model.getRoot());

	return result;
};

/**
 * Function: getContainerParent
 *
 * Returns the nearest ancestor of the given container that is itself a
 * container, or null if there is none.
 */
mxBoundaryWires.prototype.getContainerParent = function(container)
{
	var model = this.graph.getModel();
	var cell = model.getParent(container);

	while (cell != null)
	{
		if (this.isContainer(cell))
		{
			return cell;
		}

		cell = model.getParent(cell);
	}

	return null;
};

/**
 * Function: getContainerRect
 *
 * Returns the world coordinate bounds of the given container.
 */
mxBoundaryWires.prototype.getContainerRect = function(container)
{
	var model = this.graph.getModel();
	var geo = container.geometry;
	var origin = model.getOrigin(model.getParent(container));

	return {x: origin.x + geo.x, y: origin.y + geo.y,
		width: geo.width, height: geo.height};
};

/**
 * Function: computePortCenter
 *
 * Returns the world coordinate center of a relative port geometry
 * placed at (gx, gy) inside the given parent.
 */
mxBoundaryWires.prototype.computePortCenter = function(port, parent, gx, gy)
{
	var model = this.graph.getModel();
	var geo = port.geometry;
	var origin = (parent != null) ? model.getOrigin(parent) : new mxPoint(0, 0);
	var pw = (parent != null && parent.geometry != null) ? parent.geometry.width : 0;
	var ph = (parent != null && parent.geometry != null) ? parent.geometry.height : 0;
	var off = (geo.offset != null) ? geo.offset : new mxPoint(0, 0);

	return new mxPoint(origin.x + gx * pw + off.x + geo.width / 2,
		origin.y + gy * ph + off.y + geo.height / 2);
};

/**
 * Function: getPortCenter
 *
 * Returns the current world coordinate center of the given port.
 */
mxBoundaryWires.prototype.getPortCenter = function(port)
{
	var model = this.graph.getModel();

	return this.computePortCenter(port, model.getParent(port),
		port.geometry.x, port.geometry.y);
};

/**
 * Function: getEndpointPort
 *
 * Returns the port cell referenced by the sourcePort/targetPort style
 * of the given edge. Throws a TypeError if the reference is missing or
 * does not denote a relative vertex.
 */
mxBoundaryWires.prototype.getEndpointPort = function(edge, source)
{
	var model = this.graph.getModel();
	var key = (source) ? mxConstants.STYLE_SOURCE_PORT : mxConstants.STYLE_TARGET_PORT;
	var id = mxBoundaryWires.getStyleValue(edge, key);

	if (id == null)
	{
		throw new TypeError('Boundary wire edge has no ' + key + ' reference');
	}

	var port = model.getCell(id);

	if (port == null || !model.isVertex(port) || port.geometry == null ||
		!port.geometry.relative)
	{
		throw new TypeError('Boundary wire endpoint <' + id + '> is not a port');
	}

	return port;
};

/**
 * Function: checkPortInside
 *
 * Checks that the center of the given port lies strictly inside the
 * rectangle of its direct parent (if the parent is a container).
 */
mxBoundaryWires.prototype.checkPortInside = function(port, parent, gx, gy)
{
	if (this.isContainer(parent))
	{
		var rect = this.getContainerRect(parent);
		var center = this.computePortCenter(port, parent, gx, gy);

		if (!(center.x > rect.x && center.x < rect.x + rect.width &&
			center.y > rect.y && center.y < rect.y + rect.height))
		{
			throw new TypeError('Port center is not strictly inside its parent');
		}
	}
};

/**
 * Function: validatePolyline
 *
 * Checks that the given polyline consists of at least two points and
 * that every segment is horizontal or vertical and non-zero.
 */
mxBoundaryWires.prototype.validatePolyline = function(points)
{
	if (points == null || points.length < 2)
	{
		throw new TypeError('Boundary wire route needs at least two points');
	}

	for (var i = 0; i < points.length; i++)
	{
		if (typeof(points[i].x) != 'number' || typeof(points[i].y) != 'number' ||
			isNaN(points[i].x) || isNaN(points[i].y))
		{
			throw new TypeError('Boundary wire route contains an invalid point');
		}

		if (i > 0)
		{
			var dx = points[i].x - points[i - 1].x;
			var dy = points[i].y - points[i - 1].y;

			if ((dx == 0 && dy == 0) || (dx != 0 && dy != 0))
			{
				throw new TypeError('Boundary wire route segments must be ' +
					'horizontal or vertical and non-zero');
			}
		}
	}
};

/**
 * Function: getCumulativeLengths
 *
 * Returns the cumulative lengths along the given polyline.
 */
mxBoundaryWires.prototype.getCumulativeLengths = function(points)
{
	var result = [0];

	for (var i = 1; i < points.length; i++)
	{
		result.push(result[i - 1] +
			Math.abs(points[i].x - points[i - 1].x) +
			Math.abs(points[i].y - points[i - 1].y));
	}

	return result;
};

/**
 * Function: nearly
 *
 * Returns true if the two values are equal within <EPS>.
 */
mxBoundaryWires.prototype.nearly = function(a, b)
{
	return Math.abs(a - b) <= mxBoundaryWires.EPS;
};

/**
 * Function: classifyPoint
 *
 * Returns 1 if the point is strictly inside the rectangle, 0 if it lies
 * on the boundary and -1 if it is strictly outside.
 */
mxBoundaryWires.prototype.classifyPoint = function(p, rect)
{
	var EPS = mxBoundaryWires.EPS;
	var onX = this.nearly(p.x, rect.x) || this.nearly(p.x, rect.x + rect.width);
	var onY = this.nearly(p.y, rect.y) || this.nearly(p.y, rect.y + rect.height);
	var withinX = p.x > rect.x - EPS && p.x < rect.x + rect.width + EPS;
	var withinY = p.y > rect.y - EPS && p.y < rect.y + rect.height + EPS;

	if ((onX && withinY) || (onY && withinX))
	{
		return 0;
	}

	if (p.x > rect.x && p.x < rect.x + rect.width &&
		p.y > rect.y && p.y < rect.y + rect.height)
	{
		return 1;
	}

	return -1;
};

/**
 * Function: isCorner
 *
 * Returns true if the point lies on a corner of the rectangle.
 */
mxBoundaryWires.prototype.isCorner = function(p, rect)
{
	return (this.nearly(p.x, rect.x) || this.nearly(p.x, rect.x + rect.width)) &&
		(this.nearly(p.y, rect.y) || this.nearly(p.y, rect.y + rect.height));
};

/**
 * Function: computeContainerCrossings
 *
 * Computes the directed crossing events of the polyline with a single
 * container rectangle. Routes that graze a corner or run along a
 * boundary are rejected with a TypeError.
 */
mxBoundaryWires.prototype.computeContainerCrossings = function(points, cum, rect)
{
	var EPS = mxBoundaryWires.EPS;
	var events = [];
	var n = points.length;
	var cls = [];

	for (var i = 0; i < n; i++)
	{
		cls.push(this.classifyPoint(points[i], rect));
	}

	if (cls[0] == 0 || cls[n - 1] == 0)
	{
		throw new TypeError('Boundary wire route endpoint lies on a container boundary');
	}

	// Collects the crossings that happen strictly inside a segment
	for (var i = 0; i < n - 1; i++)
	{
		var a = points[i];
		var b = points[i + 1];
		var horizontal = (a.y == b.y);

		if (cls[i] == 0 || cls[i + 1] == 0)
		{
			// The on-boundary vertex itself is handled below, but a
			// segment that leaves it along the boundary line is rejected
			var on = (cls[i] == 0) ? a : b;

			if (horizontal && (this.nearly(on.y, rect.y) ||
				this.nearly(on.y, rect.y + rect.height)))
			{
				throw new TypeError('Boundary wire route runs along a container boundary');
			}

			if (!horizontal && (this.nearly(on.x, rect.x) ||
				this.nearly(on.x, rect.x + rect.width)))
			{
				throw new TypeError('Boundary wire route runs along a container boundary');
			}

			continue;
		}

		var hits = [];

		if (horizontal)
		{
			if (this.nearly(a.y, rect.y) || this.nearly(a.y, rect.y + rect.height))
			{
				var lo = Math.min(a.x, b.x);
				var hi = Math.max(a.x, b.x);

				if (hi >= rect.x - EPS && lo <= rect.x + rect.width + EPS)
				{
					throw new TypeError('Boundary wire route runs along or ' +
						'grazes a container boundary');
				}
			}
			else if (a.y > rect.y && a.y < rect.y + rect.height)
			{
				this.addCrossingCandidate(hits, a, b, rect.x, a.y);
				this.addCrossingCandidate(hits, a, b, rect.x + rect.width, a.y);
			}
		}
		else
		{
			if (this.nearly(a.x, rect.x) || this.nearly(a.x, rect.x + rect.width))
			{
				var lo = Math.min(a.y, b.y);
				var hi = Math.max(a.y, b.y);

				if (hi >= rect.y - EPS && lo <= rect.y + rect.height + EPS)
				{
					throw new TypeError('Boundary wire route runs along or ' +
						'grazes a container boundary');
				}
			}
			else if (a.x > rect.x && a.x < rect.x + rect.width)
			{
				this.addCrossingCandidate(hits, a, b, a.x, rect.y);
				this.addCrossingCandidate(hits, a, b, a.x, rect.y + rect.height);
			}
		}

		hits.sort(function(u, v) { return u.t - v.t; });

		var dir = (cls[i] > 0) ? 'out' : 'in';
		var segLen = cum[i + 1] - cum[i];

		for (var k = 0; k < hits.length; k++)
		{
			events.push({direction: dir, x: hits[k].x, y: hits[k].y,
				position: cum[i] + hits[k].t * segLen});
			dir = (dir == 'out') ? 'in' : 'out';
		}
	}

	// Collects the crossings that happen exactly at a polyline vertex
	for (var i = 1; i < n - 1; i++)
	{
		if (cls[i] == 0)
		{
			if (cls[i - 1] == 0 || cls[i + 1] == 0)
			{
				throw new TypeError('Boundary wire route runs along a container boundary');
			}

			if (this.isCorner(points[i], rect))
			{
				throw new TypeError('Boundary wire route grazes a container corner');
			}

			if (cls[i - 1] == cls[i + 1])
			{
				throw new TypeError('Boundary wire route touches a container boundary');
			}

			events.push({direction: (cls[i - 1] > 0) ? 'out' : 'in',
				x: points[i].x, y: points[i].y, position: cum[i]});
		}
	}

	events.sort(function(u, v) { return u.position - v.position; });

	// The sequence must be consistent with the start containment
	var inside = cls[0] > 0;

	for (var i = 0; i < events.length; i++)
	{
		var want = (inside) ? 'out' : 'in';

		if (events[i].direction != want)
		{
			throw new TypeError('Inconsistent container crossing sequence');
		}

		inside = !inside;
	}

	return events;
};

/**
 * Function: addCrossingCandidate
 *
 * Adds the intersection of the segment with the given boundary
 * coordinate to the hits array if it lies strictly inside the segment.
 */
mxBoundaryWires.prototype.addCrossingCandidate = function(hits, a, b, x, y)
{
	var EPS = mxBoundaryWires.EPS;
	var dx = b.x - a.x;
	var dy = b.y - a.y;
	var t = (dx != 0) ? (x - a.x) / dx : (y - a.y) / dy;

	if (t > EPS && t < 1 - EPS)
	{
		hits.push({t: t, x: x, y: y});
	}
};

/**
 * Function: computeCrossingEvents
 *
 * Computes the ordered, directed boundary crossing events of the given
 * world coordinate polyline against all containers in the model. Model
 * coordinates are used, so view scale and translate do not affect the
 * result.
 */
mxBoundaryWires.prototype.computeCrossingEvents = function(points)
{
	var events = [];
	var cum = this.getCumulativeLengths(points);
	var containers = this.getContainers();

	for (var i = 0; i < containers.length; i++)
	{
		var rect = this.getContainerRect(containers[i]);
		var partial = this.computeContainerCrossings(points, cum, rect);

		for (var j = 0; j < partial.length; j++)
		{
			partial[j].container = containers[i];
			events.push(partial[j]);
		}
	}

	events.sort(function(a, b)
	{
		if (a.position != b.position)
		{
			return a.position - b.position;
		}

		if (a.direction == b.direction)
		{
			return 0;
		}

		return (a.direction == 'out') ? -1 : 1;
	});

	return events;
};

/**
 * Function: getExpectedEvents
 *
 * Returns the crossing events implied by the model hierarchy: exit the
 * source containers up to the nearest common ancestor of the two
 * terminals, then enter the target containers. The path is empty if
 * both terminals are the same cell.
 */
mxBoundaryWires.prototype.getExpectedEvents = function(source, target)
{
	var model = this.graph.getModel();
	var sourceAnc = [];
	var cell = source;

	while (cell != null)
	{
		sourceAnc.push(cell);
		cell = model.getParent(cell);
	}

	var targetAnc = [];
	cell = target;

	while (cell != null)
	{
		targetAnc.push(cell);
		cell = model.getParent(cell);
	}

	var lca = null;

	for (var i = 0; i < sourceAnc.length && lca == null; i++)
	{
		if (mxUtils.indexOf(targetAnc, sourceAnc[i]) >= 0)
		{
			lca = sourceAnc[i];
		}
	}

	var events = [];

	for (var i = 0; i < sourceAnc.length && sourceAnc[i] != lca; i++)
	{
		if (this.isContainer(sourceAnc[i]))
		{
			events.push({container: sourceAnc[i], direction: 'out'});
		}
	}

	var down = [];

	for (var i = 0; i < targetAnc.length && targetAnc[i] != lca; i++)
	{
		if (this.isContainer(targetAnc[i]))
		{
			down.push({container: targetAnc[i], direction: 'in'});
		}
	}

	down.reverse();

	return events.concat(down);
};

/**
 * Function: describeEvents
 *
 * Returns a readable form of the given events, eg. "A:out,B:in".
 */
mxBoundaryWires.prototype.describeEvents = function(events)
{
	var parts = [];

	for (var i = 0; i < events.length; i++)
	{
		var id = (events[i].container != null) ? events[i].container.getId() : '?';
		parts.push(id + ':' + events[i].direction);
	}

	return parts.join(',');
};

/**
 * Function: matchEvents
 *
 * Checks that the actual crossing events of a route are exactly the
 * events implied by the ancestor path of the two terminals. Returns the
 * actual events (with coordinates) on success and throws a TypeError
 * otherwise.
 */
mxBoundaryWires.prototype.matchEvents = function(expected, actual)
{
	var mismatch = expected.length != actual.length;

	if (!mismatch)
	{
		for (var i = 0; i < expected.length; i++)
		{
			if (expected[i].container != actual[i].container ||
				expected[i].direction != actual[i].direction)
			{
				mismatch = true;
				break;
			}
		}
	}

	if (mismatch)
	{
		throw new TypeError('Boundary wire route crosses <' +
			this.describeEvents(actual) + '> but the terminals require <' +
			this.describeEvents(expected) + '>');
	}

	return actual;
};

/**
 * Function: splitRoute
 *
 * Splits the polyline at the crossing positions and returns the
 * interior waypoints for each of the events.length + 1 intervals.
 */
mxBoundaryWires.prototype.splitRoute = function(points, events)
{
	var EPS = mxBoundaryWires.EPS;
	var cum = this.getCumulativeLengths(points);
	var total = cum[cum.length - 1];
	var result = [];

	for (var i = 0; i <= events.length; i++)
	{
		var from = (i == 0) ? 0 : events[i - 1].position;
		var to = (i == events.length) ? total : events[i].position;
		var interior = [];

		for (var j = 1; j < points.length - 1; j++)
		{
			if (cum[j] > from + EPS && cum[j] < to - EPS)
			{
				interior.push(points[j]);
			}
		}

		result.push(interior);
	}

	return result;
};

/**
 * Function: pointsEqual
 *
 * Returns true if the two point arrays contain the same coordinates.
 * Null arrays are treated as empty.
 */
mxBoundaryWires.prototype.pointsEqual = function(a, b)
{
	a = (a != null) ? a : [];
	b = (b != null) ? b : [];

	if (a.length != b.length)
	{
		return false;
	}

	for (var i = 0; i < a.length; i++)
	{
		if (a[i].x != b[i].x || a[i].y != b[i].y)
		{
			return false;
		}
	}

	return true;
};

/**
 * Function: copyPoints
 *
 * Returns a copy of the given points as <mxPoint> instances.
 */
mxBoundaryWires.prototype.copyPoints = function(points)
{
	var result = [];

	if (points != null)
	{
		for (var i = 0; i < points.length; i++)
		{
			if (points[i] == null)
			{
				throw new TypeError('Boundary wire route contains a null point');
			}

			result.push(new mxPoint(Number(points[i].x), Number(points[i].y)));
		}
	}

	return result;
};

/**
 * Function: getRoute
 *
 * Returns the stored world coordinate route of a boundary enabled
 * logical edge.
 */
mxBoundaryWires.prototype.getRoute = function(edge)
{
	var model = this.graph.getModel();
	var geo = edge.geometry;
	var origin = model.getOrigin(model.getParent(edge));
	var pts = (geo != null && geo.points != null) ? geo.points : [];
	var result = [];

	for (var i = 0; i < pts.length; i++)
	{
		result.push(new mxPoint(pts[i].x + origin.x, pts[i].y + origin.y));
	}

	return result;
};

/**
 * Function: storeRoute
 *
 * Stores the given world coordinate route on the logical edge, relative
 * to the origin of the edge's current parent.
 */
mxBoundaryWires.prototype.storeRoute = function(edge, points)
{
	var model = this.graph.getModel();
	var origin = model.getOrigin(model.getParent(edge));
	var local = [];

	for (var i = 0; i < points.length; i++)
	{
		local.push(new mxPoint(points[i].x - origin.x, points[i].y - origin.y));
	}

	var geo = edge.geometry;

	if (geo == null || !this.pointsEqual(geo.points, local))
	{
		geo = (geo != null) ? geo.clone() : new mxGeometry();
		geo.points = local;
		model.setGeometry(edge, geo);
	}
};

/**
 * Function: createRelayGeometry
 *
 * Returns the relative geometry for a relay port centered at the given
 * world coordinate crossing point on the given container.
 */
mxBoundaryWires.prototype.createRelayGeometry = function(container, x, y)
{
	var size = mxBoundaryWires.RELAY_SIZE;
	var rect = this.getContainerRect(container);
	var geo = new mxGeometry((x - rect.x) / rect.width,
		(y - rect.y) / rect.height, size, size);
	geo.relative = true;
	geo.offset = new mxPoint(-size / 2, -size / 2);

	return geo;
};

/**
 * Function: relayGeometryEquals
 *
 * Returns true if the given geometry matches the target relay geometry.
 */
mxBoundaryWires.prototype.relayGeometryEquals = function(geo, target)
{
	return geo != null && geo.relative == target.relative &&
		geo.x == target.x && geo.y == target.y &&
		geo.width == target.width && geo.height == target.height &&
		((geo.offset == null && target.offset == null) ||
			(geo.offset != null && target.offset != null &&
			geo.offset.x == target.offset.x && geo.offset.y == target.offset.y));
};

/**
 * Function: createRelayStyle
 *
 * Returns the style for a relay port. The boundaryWire keys persist the
 * identity of the relay so it can be claimed after a codec round-trip.
 */
mxBoundaryWires.prototype.createRelayStyle = function(edgeId, containerId, direction, index)
{
	return 'boundaryWire=relay;boundaryEdge=' + edgeId +
		';boundaryContainer=' + containerId +
		';boundaryDirection=' + direction +
		';boundaryIndex=' + index +
		';shape=ellipse;fillColor=#ffffff;strokeColor=#666666;';
};

/**
 * Function: createSegmentStyle
 *
 * Returns the style for a segment edge. The boundaryFrom/boundaryTo
 * keys are the boundary keys (or @source/@target for the logical
 * endpoints) that identify the interval. The sourcePort/targetPort
 * keys reference the relay ports (or logical ports) whose centers are
 * the segment endpoints, so they participate in the terminal port
 * computation of <mxGraphView>.
 */
mxBoundaryWires.prototype.createSegmentStyle = function(edgeId, index, fromKey, toKey,
	sourcePort, targetPort)
{
	return 'boundaryWire=segment;boundaryEdge=' + edgeId +
		';boundaryIndex=' + index +
		';boundaryFrom=' + fromKey +
		';boundaryTo=' + toKey +
		';sourcePort=' + sourcePort +
		';targetPort=' + targetPort +
		';noEdgeStyle=1;';
};

/**
 * Function: getEntry
 *
 * Returns or creates the collect entry for the given logical edge ID.
 */
mxBoundaryWires.prototype.getEntry = function(result, id)
{
	if (result[id] == null)
	{
		result[id] = {edge: null, relays: {}, segments: []};
	}

	return result[id];
};

/**
 * Function: collect
 *
 * Scans the model and returns the boundary wire associations per
 * logical edge ID. Associations are derived from the persisted
 * boundaryWire styles, so this reflects the current model state across
 * undo/redo and codec round-trips.
 */
mxBoundaryWires.prototype.collect = function()
{
	var model = this.graph.getModel();
	var result = {};

	var visit = mxUtils.bind(this, function(parent)
	{
		for (var i = 0; i < model.getChildCount(parent); i++)
		{
			var child = model.getChildAt(parent, i);
			var marker = mxBoundaryWires.getBoundaryMarker(child);

			if (marker == 'logical')
			{
				this.getEntry(result, child.getId()).edge = child;
			}
			else if (marker == 'relay')
			{
				var entry = this.getEntry(result,
					mxBoundaryWires.getStyleValue(child, 'boundaryEdge'));
				var key = mxBoundaryWires.getStyleValue(child, 'boundaryContainer') +
					'|' + mxBoundaryWires.getStyleValue(child, 'boundaryDirection');
				entry.relays[key] = {cell: child,
					index: Number(mxBoundaryWires.getStyleValue(child, 'boundaryIndex'))};
			}
			else if (marker == 'segment')
			{
				var entry = this.getEntry(result,
					mxBoundaryWires.getStyleValue(child, 'boundaryEdge'));
				entry.segments.push({cell: child,
					index: Number(mxBoundaryWires.getStyleValue(child, 'boundaryIndex')),
					from: mxBoundaryWires.getStyleValue(child, 'boundaryFrom'),
					to: mxBoundaryWires.getStyleValue(child, 'boundaryTo')});
			}

			visit(child);
		}
	});

	visit(model.getRoot());

	for (var id in result)
	{
		result[id].segments.sort(function(a, b) { return a.index - b.index; });
	}

	return result;
};

/**
 * Function: add
 *
 * Enables boundary segmentation for the given logical edge. The points
 * are the world coordinate route of the edge including the centers of
 * the first and last port. The edge object, its ID and its value are
 * not modified; the edge is hidden and the route is displayed as relay
 * ports on every crossed container boundary plus one segment edge per
 * container interval. Returns the edge. Throws a TypeError if the route
 * is not a valid orthogonal polyline or its crossing sequence does not
 * match the ancestor path of the two terminals.
 */
mxBoundaryWires.prototype.add = function(edge, points)
{
	var model = this.graph.getModel();

	if (edge == null || !model.isEdge(edge) || !model.contains(edge))
	{
		throw new TypeError('Boundary wire target is not an edge of the model');
	}

	if (mxBoundaryWires.getBoundaryMarker(edge) != null)
	{
		throw new TypeError('Edge is already boundary enabled');
	}

	var srcPort = this.getEndpointPort(edge, true);
	var dstPort = this.getEndpointPort(edge, false);
	var srcTerm = model.getParent(srcPort);
	var dstTerm = model.getParent(dstPort);

	if (model.getTerminal(edge, true) != srcTerm ||
		model.getTerminal(edge, false) != dstTerm)
	{
		throw new TypeError('Edge terminals must be the direct parents of their ports');
	}

	var pts = this.copyPoints(points);
	this.validatePolyline(pts);
	this.checkEndpoint(pts[0], this.getPortCenter(srcPort));
	this.checkEndpoint(pts[pts.length - 1], this.getPortCenter(dstPort));
	this.checkPortInside(srcPort, srcTerm, srcPort.geometry.x, srcPort.geometry.y);
	this.checkPortInside(dstPort, dstTerm, dstPort.geometry.x, dstPort.geometry.y);

	var expected = this.getExpectedEvents(srcTerm, dstTerm);
	var events = this.matchEvents(expected, this.computeCrossingEvents(pts));

	model.beginUpdate();
	try
	{
		// Marks, hides and stores the route on the logical edge
		var style = model.getStyle(edge);
		style = (style != null && style.length > 0) ? style : '';

		if (style.length > 0 && style.charAt(style.length - 1) != ';')
		{
			style += ';';
		}

		model.setStyle(edge, style + 'boundaryWire=logical;');
		model.setVisible(edge, false);
		this.storeRoute(edge, pts);
		this.rebuildSegments(edge, pts, events, null);
	}
	finally
	{
		model.endUpdate();
	}

	return edge;
};

/**
 * Function: checkEndpoint
 *
 * Checks that two points coincide within <ENDPOINT_TOLERANCE>.
 */
mxBoundaryWires.prototype.checkEndpoint = function(a, b)
{
	if (Math.abs(a.x - b.x) > mxBoundaryWires.ENDPOINT_TOLERANCE ||
		Math.abs(a.y - b.y) > mxBoundaryWires.ENDPOINT_TOLERANCE)
	{
		throw new TypeError('Boundary wire route endpoint (' + a.x + ', ' + a.y +
			') does not match the port center (' + b.x + ', ' + b.y + ')');
	}
};

/**
 * Function: rebuildSegments
 *
 * Creates or updates the relay ports and segment edges for the given
 * logical edge, reusing existing cells whose boundary keys are still
 * present and removing the ones that are no longer needed. The info
 * argument is the collect entry for the edge or null.
 */
mxBoundaryWires.prototype.rebuildSegments = function(edge, points, events, info)
{
	var model = this.graph.getModel();
	var edgeId = edge.getId();
	var srcPortId = mxBoundaryWires.getStyleValue(edge, mxConstants.STYLE_SOURCE_PORT);
	var dstPortId = mxBoundaryWires.getStyleValue(edge, mxConstants.STYLE_TARGET_PORT);
	var srcTerm = model.getTerminal(edge, true);
	var dstTerm = model.getTerminal(edge, false);
	var oldRelays = (info != null) ? info.relays : {};
	var oldSegments = (info != null) ? info.segments : [];

	// Computes the owner of each interval between the crossings
	var layer = this.graph.getDefaultParent();
	var owners = [];
	var current = (this.isContainer(srcTerm)) ? srcTerm : layer;
	owners.push(current);

	for (var i = 0; i < events.length; i++)
	{
		if (events[i].direction == 'out')
		{
			var parent = this.getContainerParent(events[i].container);
			current = (parent != null) ? parent : layer;
		}
		else
		{
			current = events[i].container;
		}

		owners.push(current);
	}

	// Creates or reuses the relay ports for the crossings
	var relays = [];
	var keepRelay = {};

	for (var i = 0; i < events.length; i++)
	{
		var evt = events[i];
		var key = evt.container.getId() + '|' + evt.direction;
		var geo = this.createRelayGeometry(evt.container, evt.x, evt.y);
		var entry = oldRelays[key];

		if (entry != null)
		{
			keepRelay[key] = true;

			if (!this.relayGeometryEquals(entry.cell.geometry, geo))
			{
				model.setGeometry(entry.cell, geo);
			}

			// Keeps the persisted identity (including the index) current
			var style = this.createRelayStyle(edgeId, evt.container.getId(), evt.direction, i);

			if (entry.cell.style != style)
			{
				model.setStyle(entry.cell, style);
			}

			relays.push(entry.cell);
		}
		else
		{
			var relay = new mxCell(null, geo,
				this.createRelayStyle(edgeId, evt.container.getId(), evt.direction, i));
			relay.vertex = true;
			relay.id = edgeId + '/boundary/' + evt.container.getId() + '/' + evt.direction;
			model.add(evt.container, relay);
			relays.push(relay);
		}
	}

	for (var key in oldRelays)
	{
		if (!keepRelay[key])
		{
			model.remove(oldRelays[key].cell);
		}
	}

	// Creates or reuses one segment edge per interval
	var interiors = this.splitRoute(points, events);
	var keepSegment = {};
	var oldSegmentMap = {};

	for (var i = 0; i < oldSegments.length; i++)
	{
		oldSegmentMap[oldSegments[i].from + '>' + oldSegments[i].to] = oldSegments[i].cell;
	}

	for (var i = 0; i <= events.length; i++)
	{
		var fromKey = (i == 0) ? '@source' :
			events[i - 1].container.getId() + '|' + events[i - 1].direction;
		var toKey = (i == events.length) ? '@target' :
			events[i].container.getId() + '|' + events[i].direction;
		var owner = owners[i];
		var source = (i == 0) ? srcTerm : events[i - 1].container;
		var sourcePort = (i == 0) ? srcPortId : relays[i - 1].getId();
		var target = (i == events.length) ? dstTerm : events[i].container;
		var targetPort = (i == events.length) ? dstPortId : relays[i].getId();
		var style = this.createSegmentStyle(edgeId, i, fromKey, toKey, sourcePort, targetPort);
		var origin = model.getOrigin(owner);
		var local = [];

		for (var j = 0; j < interiors[i].length; j++)
		{
			local.push(new mxPoint(interiors[i][j].x - origin.x,
				interiors[i][j].y - origin.y));
		}

		var existing = oldSegmentMap[fromKey + '>' + toKey];

		if (existing != null)
		{
			keepSegment[fromKey + '>' + toKey] = true;

			if (model.getParent(existing) != owner)
			{
				model.add(owner, existing);
			}

			if (model.getTerminal(existing, true) != source)
			{
				model.setTerminal(existing, source, true);
			}

			if (model.getTerminal(existing, false) != target)
			{
				model.setTerminal(existing, target, false);
			}

			if (existing.style != style)
			{
				model.setStyle(existing, style);
			}

			var oldPoints = (existing.geometry != null) ? existing.geometry.points : null;

			if (!this.pointsEqual(oldPoints, local))
			{
				var geo = (existing.geometry != null) ? existing.geometry.clone() : new mxGeometry();
				geo.points = (local.length > 0) ? local : null;
				model.setGeometry(existing, geo);
			}
		}
		else
		{
			var geo = new mxGeometry();
			geo.points = (local.length > 0) ? local : null;
			var segment = new mxCell(null, geo, style);
			segment.edge = true;
			segment.id = edgeId + '/boundary/' + fromKey + '/' + toKey;
			segment.setTerminal(source, true);
			segment.setTerminal(target, false);
			model.add(owner, segment);
		}
	}

	for (var i = 0; i < oldSegments.length; i++)
	{
		var key = oldSegments[i].from + '>' + oldSegments[i].to;

		if (!keepSegment[key])
		{
			model.remove(oldSegments[i].cell);
		}
	}
};

/**
 * Function: transfer
 *
 * Re-attaches logical ports and re-routes the affected logical edges in
 * a single transaction. The moves array contains {port, parent, x, y}
 * entries where x and y are the new relative position of the port in
 * the new parent (width, height and offset of the port are kept). The
 * routes array contains {edge, points} entries with the new world
 * coordinate route of every affected logical edge.
 *
 * The whole group is validated against the final port ownership before
 * any change is made; missing routes, duplicate ports or edges, illegal
 * parents and wrong crossing sequences throw a TypeError and leave the
 * model, the derived cells, the selection and the existing redo history
 * untouched. Returns false if the request would not change anything,
 * true if it was applied.
 */
mxBoundaryWires.prototype.transfer = function(moves, routes)
{
	var model = this.graph.getModel();
	moves = (moves != null) ? moves : [];
	routes = (routes != null) ? routes : [];

	// Validates the moves structurally
	var moveByPort = {};
	var moveList = [];

	for (var i = 0; i < moves.length; i++)
	{
		var port = moves[i].port;
		var parent = moves[i].parent;

		if (port == null || !model.contains(port) || !model.isVertex(port) ||
			port.geometry == null || !port.geometry.relative)
		{
			throw new TypeError('Transfer move does not reference a port');
		}

		if (mxBoundaryWires.getBoundaryMarker(port) != null)
		{
			throw new TypeError('Derived boundary wire cells cannot be moved');
		}

		if (moveByPort[port.getId()] != null)
		{
			throw new TypeError('Duplicate transfer move for port <' + port.getId() + '>');
		}

		if (parent == null || !model.contains(parent) || !model.isVertex(parent) ||
			parent == model.getRoot() ||
			(parent.geometry != null && parent.geometry.relative) ||
			parent == port || model.isAncestor(port, parent))
		{
			throw new TypeError('Illegal parent for port <' + port.getId() + '>');
		}

		var x = Number(moves[i].x);
		var y = Number(moves[i].y);

		if (isNaN(x) || isNaN(y))
		{
			throw new TypeError('Transfer move has an invalid position');
		}

		var move = {port: port, parent: parent, x: x, y: y};
		moveByPort[port.getId()] = move;
		moveList.push(move);
	}

	// Validates the routes structurally
	var routeByEdge = {};
	var routeList = [];

	for (var i = 0; i < routes.length; i++)
	{
		var edge = routes[i].edge;

		if (edge == null || !model.contains(edge) || !model.isEdge(edge))
		{
			throw new TypeError('Transfer route does not reference an edge of the model');
		}

		if (routeByEdge[edge.getId()] != null)
		{
			throw new TypeError('Duplicate transfer route for edge <' + edge.getId() + '>');
		}

		if (mxBoundaryWires.getBoundaryMarker(edge) != 'logical')
		{
			throw new TypeError('Transfer route edge <' + edge.getId() +
				'> is not boundary enabled');
		}

		var route = {edge: edge, points: this.copyPoints(routes[i].points)};
		routeByEdge[edge.getId()] = route;
		routeList.push(route);
	}

	// Every boundary enabled edge that references a moved port is
	// affected and needs a new route
	var info = this.collect();

	for (var id in info)
	{
		var logical = info[id].edge;

		if (logical != null)
		{
			var sp = mxBoundaryWires.getStyleValue(logical, mxConstants.STYLE_SOURCE_PORT);
			var tp = mxBoundaryWires.getStyleValue(logical, mxConstants.STYLE_TARGET_PORT);

			if ((moveByPort[sp] != null || moveByPort[tp] != null) &&
				routeByEdge[id] == null)
			{
				throw new TypeError('Missing transfer route for affected edge <' + id + '>');
			}
		}
	}

	// Computes the final port ownership and centers
	var finalParent = mxUtils.bind(this, function(port)
	{
		var move = moveByPort[port.getId()];

		return (move != null) ? move.parent : model.getParent(port);
	});

	var finalCenter = mxUtils.bind(this, function(port)
	{
		var move = moveByPort[port.getId()];
		var parent = finalParent(port);

		return this.computePortCenter(port, parent,
			(move != null) ? move.x : port.geometry.x,
			(move != null) ? move.y : port.geometry.y);
	});

	// The final port centers must lie strictly inside their parents
	for (var i = 0; i < moveList.length; i++)
	{
		this.checkPortInside(moveList[i].port, moveList[i].parent,
			moveList[i].x, moveList[i].y);
	}

	// Validates every route against the final ownership
	var plans = [];

	for (var i = 0; i < routeList.length; i++)
	{
		var edge = routeList[i].edge;
		var pts = routeList[i].points;
		var srcPort = this.getEndpointPort(edge, true);
		var dstPort = this.getEndpointPort(edge, false);

		this.validatePolyline(pts);
		this.checkEndpoint(pts[0], finalCenter(srcPort));
		this.checkEndpoint(pts[pts.length - 1], finalCenter(dstPort));

		var srcTerm = finalParent(srcPort);
		var dstTerm = finalParent(dstPort);
		var expected = this.getExpectedEvents(srcTerm, dstTerm);
		var events = this.matchEvents(expected, this.computeCrossingEvents(pts));

		plans.push({edge: edge, points: pts, events: events,
			srcTerm: srcTerm, dstTerm: dstTerm});
	}

	// Detects whether anything would change at all
	var dirty = false;

	for (var i = 0; i < moveList.length && !dirty; i++)
	{
		var geo = moveList[i].port.geometry;
		dirty = model.getParent(moveList[i].port) != moveList[i].parent ||
			geo.x != moveList[i].x || geo.y != moveList[i].y;
	}

	for (var i = 0; i < plans.length && !dirty; i++)
	{
		dirty = model.getTerminal(plans[i].edge, true) != plans[i].srcTerm ||
			model.getTerminal(plans[i].edge, false) != plans[i].dstTerm ||
			!this.pointsEqual(this.getRoute(plans[i].edge), plans[i].points);
	}

	if (!dirty)
	{
		return false;
	}

	// Applies the whole group in a single transaction
	model.beginUpdate();
	try
	{
		for (var i = 0; i < moveList.length; i++)
		{
			var move = moveList[i];

			if (model.getParent(move.port) != move.parent)
			{
				model.add(move.parent, move.port);
			}

			var geo = move.port.geometry;

			if (geo.x != move.x || geo.y != move.y)
			{
				geo = geo.clone();
				geo.x = move.x;
				geo.y = move.y;
				model.setGeometry(move.port, geo);
			}
		}

		for (var i = 0; i < plans.length; i++)
		{
			var plan = plans[i];

			if (model.getTerminal(plan.edge, true) != plan.srcTerm)
			{
				model.setTerminal(plan.edge, plan.srcTerm, true);
			}

			if (model.getTerminal(plan.edge, false) != plan.dstTerm)
			{
				model.setTerminal(plan.edge, plan.dstTerm, false);
			}

			this.storeRoute(plan.edge, plan.points);
			this.rebuildSegments(plan.edge, plan.points, plan.events,
				info[plan.edge.getId()]);
		}
	}
	finally
	{
		model.endUpdate();
	}

	return true;
};

/**
 * Function: inspect
 *
 * Returns the current boundary wire state of the given logical edge as
 * {crossings, segments} or null if the edge is not boundary enabled.
 * Each crossing is {container, direction, x, y, cell} with the world
 * coordinate crossing point and the relay port cell. Each segment is
 * {cell, parent, points} with the world coordinate polyline of the
 * segment including its endpoints. Concatenating the segment points
 * restores the route that was passed to <add> or <transfer>.
 */
mxBoundaryWires.prototype.inspect = function(edge)
{
	if (edge == null || edge.getId == null)
	{
		return null;
	}

	var info = this.collect()[edge.getId()];

	if (info == null || info.edge == null)
	{
		return null;
	}

	var model = this.graph.getModel();
	var relays = [];

	for (var key in info.relays)
	{
		relays.push(info.relays[key]);
	}

	relays.sort(function(a, b) { return a.index - b.index; });

	var crossings = [];

	for (var i = 0; i < relays.length; i++)
	{
		var center = this.getPortCenter(relays[i].cell);
		crossings.push({container: model.getParent(relays[i].cell),
			direction: mxBoundaryWires.getStyleValue(relays[i].cell, 'boundaryDirection'),
			x: center.x, y: center.y, cell: relays[i].cell});
	}

	var segments = [];

	for (var i = 0; i < info.segments.length; i++)
	{
		segments.push({cell: info.segments[i].cell,
			parent: model.getParent(info.segments[i].cell),
			points: this.getSegmentPoints(info.segments[i].cell)});
	}

	return {crossings: crossings, segments: segments};
};

/**
 * Function: getSegmentPoints
 *
 * Returns the world coordinate polyline of the given segment edge,
 * including the centers of the referenced endpoint ports.
 */
mxBoundaryWires.prototype.getSegmentPoints = function(segment)
{
	var model = this.graph.getModel();
	var origin = model.getOrigin(model.getParent(segment));
	var result = [];
	var sourcePort = model.getCell(
		mxBoundaryWires.getStyleValue(segment, mxConstants.STYLE_SOURCE_PORT));
	var targetPort = model.getCell(
		mxBoundaryWires.getStyleValue(segment, mxConstants.STYLE_TARGET_PORT));

	if (sourcePort != null)
	{
		result.push(this.getPortCenter(sourcePort));
	}

	var pts = (segment.geometry != null && segment.geometry.points != null) ?
		segment.geometry.points : [];

	for (var i = 0; i < pts.length; i++)
	{
		result.push(new mxPoint(pts[i].x + origin.x, pts[i].y + origin.y));
	}

	if (targetPort != null)
	{
		result.push(this.getPortCenter(targetPort));
	}

	return result;
};
