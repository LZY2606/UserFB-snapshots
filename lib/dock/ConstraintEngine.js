/**
 * ConstraintEngine implements the single set of size rules shared by horizontal
 * and vertical splitters and by tab (fill) groups.
 *
 * Sizes are always integers. A leaf panel's allowed range is taken from the
 * dock manager's constraint map, keyed by PanelContainer.elementContent.id.
 *
 *  - A horizontal split's width range  = sum of child width ranges  + splitter bars,
 *    its height range = intersection of child height ranges.
 *  - A vertical split is the transpose.
 *  - A fill (tab) group must fit every child, including hidden tabs, inside one
 *    content area. The tab strip and its separator consume extra height.
 *
 * Nothing in this file touches the DOM tree; solving a hypothetical tree is
 * therefore side effect free, which is what the dock wheel preview relies on.
 */
dockspawn.ConstraintEngine = function(dockManager)
{
    this.dockManager = dockManager;
    this._splitterSize = null;
    this._tabStripSize = null;
};

dockspawn.ConstraintEngine.prototype = {
    constructor: dockspawn.ConstraintEngine,

    /** Thickness of one splitter bar, read from a real bar element. */
    splitterSize: function()
    {
        if (this._splitterSize !== null)
            return this._splitterSize;
        var bar = document.createElement('div');
        bar.classList.add('splitbar-vertical');
        var size = bar.clientWidth;
        this._splitterSize = size > 0 ? size : 5;
        return this._splitterSize;
    },

    /** Height of a visible tab strip plus its separator line. */
    tabStripSize: function()
    {
        if (this._tabStripSize !== null)
            return this._tabStripSize;
        var list = document.createElement('div');
        list.classList.add('tab-handle-list-container');
        var separator = document.createElement('div');
        separator.classList.add('tab-handle-content-seperator');
        var size = list.clientHeight + separator.clientHeight;
        this._tabStripSize = size > 0 ? size : 20;
        return this._tabStripSize;
    },

    /** Raw configured bounds for a leaf panel id; min defaults to 0, max to null. */
    panelBounds: function(id)
    {
        var map = this.dockManager._constraintMap || {};
        var entry = map[id] || {};
        var minWidth = entry.minWidth === undefined || entry.minWidth === null ? 0 : entry.minWidth;
        var minHeight = entry.minHeight === undefined || entry.minHeight === null ? 0 : entry.minHeight;
        var maxWidth = entry.maxWidth === undefined ? null : entry.maxWidth;
        var maxHeight = entry.maxHeight === undefined ? null : entry.maxHeight;
        return {minWidth: minWidth, maxWidth: maxWidth, minHeight: minHeight, maxHeight: maxHeight};
    },

    _isPanelNode: function(node)
    {
        return node && node.container && node.container.containerType === 'panel';
    },

    /**
     * Compute the inclusive [min, max] size interval of a node's outer frame.
     * A max of null means unbounded.
     */
    measureNode: function(node)
    {
        if (this._isPanelNode(node))
        {
            var bounds = this.panelBounds(node.container.elementContent.id);
            return {
                minWidth: bounds.minWidth,
                maxWidth: bounds.maxWidth,
                minHeight: bounds.minHeight,
                maxHeight: bounds.maxHeight
            };
        }

        var type = node.container.containerType;
        if (type === 'horizontal' || type === 'vertical')
        {
            var horizontalSplit = type === 'horizontal';
            var barSize = this.splitterSize();
            var bars = Math.max(0, node.children.length - 1) * barSize;
            // Bars only consume space on the split axis; the cross axis starts
            // from the interval identities (min 0, unbounded max).
            var minWidth = horizontalSplit ? bars : 0;
            var minHeight = horizontalSplit ? 0 : bars;
            var maxWidth = horizontalSplit ? bars : null;
            var maxHeight = horizontalSplit ? null : bars;
            var mainUnbounded = false;
            for (var i = 0; i < node.children.length; i++)
            {
                var child = this.measureNode(node.children[i]);
                if (horizontalSplit)
                {
                    minWidth += child.minWidth;
                    minHeight = Math.max(minHeight, child.minHeight);
                    if (child.maxWidth === null) mainUnbounded = true;
                    else maxWidth += child.maxWidth;
                    maxHeight = this._intersectMax(maxHeight, child.maxHeight);
                }
                else
                {
                    minHeight += child.minHeight;
                    minWidth = Math.max(minWidth, child.minWidth);
                    if (child.maxHeight === null) mainUnbounded = true;
                    else maxHeight += child.maxHeight;
                    maxWidth = this._intersectMax(maxWidth, child.maxWidth);
                }
            }
            if (horizontalSplit && mainUnbounded) maxWidth = null;
            if (!horizontalSplit && mainUnbounded) maxHeight = null;
            return {
                minWidth: minWidth, maxWidth: maxWidth,
                minHeight: minHeight, maxHeight: maxHeight
            };
        }

        if (type === 'fill')
        {
            // Every tab must fit inside the shared content area, so its interval
            // is the envelope (max of minimums, min of maximums) of the children.
            var contentMinWidth = 0;
            var contentMinHeight = 0;
            var contentMaxWidth = null;
            var contentMaxHeight = null;
            for (var j = 0; j < node.children.length; j++)
            {
                var range = this.measureNode(node.children[j]);
                contentMinWidth = Math.max(contentMinWidth, range.minWidth);
                contentMinHeight = Math.max(contentMinHeight, range.minHeight);
                contentMaxWidth = this._intersectMax(contentMaxWidth, range.maxWidth);
                contentMaxHeight = this._intersectMax(contentMaxHeight, range.maxHeight);
            }
            // An empty fill (e.g. an empty document manager) has no content demands.
            if (node.children.length === 0)
            {
                contentMaxWidth = null;
                contentMaxHeight = null;
            }
            var strip = node.children.length > 0 ? this.tabStripSize() : 0;
            return {
                minWidth: contentMinWidth,
                maxWidth: contentMaxWidth,
                minHeight: contentMinHeight + strip,
                maxHeight: contentMaxHeight === null ? null : contentMaxHeight + strip
            };
        }

        throw new dockspawn.Exception('Cannot measure unknown container type: ' + type);
    },

    _intersectMax: function(current, candidate)
    {
        if (candidate === null) return current;
        if (current === null) return candidate;
        return Math.min(current, candidate);
    },

    /** Whether an outer frame of the given size satisfies a node's interval. */
    fits: function(node, width, height)
    {
        var range = this.measureNode(node);
        if (width < range.minWidth || height < range.minHeight) return false;
        if (range.maxWidth !== null && width > range.maxWidth) return false;
        if (range.maxHeight !== null && height > range.maxHeight) return false;
        return true;
    },

    /**
     * Distribute an integer total along one split axis.
     *
     * Returns x[i] = clamp(lambda * weight[i], min[i], max[i]) whose sum is
     * exactly [total], with the leftover pixels assigned by largest fractional
     * part (ties keep child order). Returns null when no feasible allocation
     * exists.
     */
    allocateAxis: function(total, weights, mins, maxs)
    {
        var n = weights.length;
        var minSum = 0;
        var maxSum = 0;
        var unbounded = false;
        for (var i = 0; i < n; i++)
        {
            minSum += mins[i];
            if (maxs[i] === null) unbounded = true;
            else maxSum += maxs[i];
        }
        if (total < minSum) return null;
        if (!unbounded && total > maxSum) return null;

        var weightSum = 0;
        for (var w = 0; w < n; w++) weightSum += weights[w];
        if (!(weightSum > 0)) return null;

        var base = new Array(n);
        var fractions = new Array(n);
        var fixed = new Array(n);
        for (var k = 0; k < n; k++) fixed[k] = false;

        var remaining = total;
        var activeWeight = weightSum;
        // Iteratively pin children whose proportional share leaves their range.
        for (var pass = 0; pass < n; pass++)
        {
            var changed = false;
            for (var c = 0; c < n; c++)
            {
                if (fixed[c]) continue;
                var raw = (remaining * weights[c]) / activeWeight;
                var capped = maxs[c] !== null && raw > maxs[c];
                if (raw < mins[c] || capped)
                {
                    var pinned = raw < mins[c] ? mins[c] : maxs[c];
                    base[c] = pinned;
                    fractions[c] = 0;
                    fixed[c] = true;
                    remaining -= pinned;
                    activeWeight -= weights[c];
                    changed = true;
                }
            }
            if (!changed) break;
            if (activeWeight <= 0 && remaining !== 0) return null;
        }

        var floorSum = 0;
        for (var a = 0; a < n; a++)
        {
            if (fixed[a]) { floorSum += base[a]; continue; }
            var exact = (remaining * weights[a]) / activeWeight;
            var floored = Math.floor(exact);
            base[a] = floored;
            fractions[a] = exact - floored;
            floorSum += floored;
        }

        var leftover = total - floorSum;
        if (leftover < 0) return null;
        var order = [];
        for (var o = 0; o < n; o++) if (!fixed[o]) order.push(o);
        order.sort(function(p, q)
        {
            if (fractions[q] !== fractions[p]) return fractions[q] - fractions[p];
            return p - q; // tie keeps the original child order
        });
        var guard = 0;
        while (leftover > 0)
        {
            var progressed = false;
            for (var t = 0; t < order.length && leftover > 0; t++)
            {
                var idx = order[t];
                if (maxs[idx] === null || base[idx] < maxs[idx])
                {
                    base[idx]++;
                    leftover--;
                    progressed = true;
                }
            }
            if (!progressed) return null;
            if (++guard > total + n + 1) return null;
        }

        for (var v = 0; v < n; v++)
        {
            if (base[v] < mins[v]) return null;
            if (maxs[v] !== null && base[v] > maxs[v]) return null;
        }
        return base;
    },

    /**
     * Solve a whole (possibly hypothetical) tree for an outer frame of
     * width x height. Returns a map keyed by DockNode -> {x, y, width, height},
     * expressed relative to the frame's top-left corner, or null when the
     * frame cannot satisfy every constraint. No DOM is touched.
     *
     * [pins] optionally maps a split node to an array whose entries are either
     * an exact integer size for that child or null ("size by weight"). It is
     * used by splitter drags to freeze the two dragged subtrees.
     */
    solveTree: function(node, width, height, pins)
    {
        var layout = new Map();
        var ok = this._solve(node, 0, 0, width, height, layout, pins || new Map());
        return ok ? layout : null;
    },

    _solve: function(node, x, y, width, height, layout, pins)
    {
        if (width < 0 || height < 0) return false;
        var range = this.measureNode(node);
        if (width < range.minWidth || height < range.minHeight) return false;
        if (range.maxWidth !== null && width > range.maxWidth) return false;
        if (range.maxHeight !== null && height > range.maxHeight) return false;

        layout.set(node, {x: x, y: y, width: width, height: height});

        var type = node.container.containerType;
        if (type === 'panel') return true;

        if (type === 'horizontal' || type === 'vertical')
        {
            var horizontal = type === 'horizontal';
            var barSize = this.splitterSize();
            var count = node.children.length;
            var weights = this.dockManager.getNodeWeights(node);
            var mins = new Array(count);
            var maxs = new Array(count);
            var childRanges = new Array(count);
            for (var i = 0; i < count; i++)
            {
                childRanges[i] = this.measureNode(node.children[i]);
                if (horizontal)
                {
                    mins[i] = childRanges[i].minWidth;
                    maxs[i] = childRanges[i].maxWidth;
                }
                else
                {
                    mins[i] = childRanges[i].minHeight;
                    maxs[i] = childRanges[i].maxHeight;
                }
            }
            var total = (horizontal ? width : height) - (count - 1) * barSize;
            var sizes = this._allocateWithPins(total, weights, mins, maxs, pins.get(node));
            if (!sizes) return false;

            var crossMin = 0;
            var crossMax = null;
            for (var c = 0; c < count; c++)
            {
                if (horizontal)
                {
                    crossMin = Math.max(crossMin, childRanges[c].minHeight);
                    crossMax = this._intersectMax(crossMax, childRanges[c].maxHeight);
                }
                else
                {
                    crossMin = Math.max(crossMin, childRanges[c].minWidth);
                    crossMax = this._intersectMax(crossMax, childRanges[c].maxWidth);
                }
            }
            var cross = horizontal ? height : width;
            if (cross < crossMin) return false;
            if (crossMax !== null && cross > crossMax) return false;

            var offset = 0;
            for (var k = 0; k < count; k++)
            {
                var childWidth = horizontal ? sizes[k] : width;
                var childHeight = horizontal ? height : sizes[k];
                var childX = horizontal ? x + offset : x;
                var childY = horizontal ? y : y + offset;
                if (!this._solve(node.children[k], childX, childY, childWidth, childHeight, layout, pins))
                    return false;
                offset += sizes[k] + barSize;
            }
            return true;
        }

        if (type === 'fill')
        {
            var strip = node.children.length > 0 ? this.tabStripSize() : 0;
            var contentWidth = width;
            var contentHeight = height - strip;
            if (contentHeight < 0) return false;
            for (var f = 0; f < node.children.length; f++)
            {
                var childNode = node.children[f];
                var childRange = this.measureNode(childNode);
                if (contentWidth < childRange.minWidth || contentHeight < childRange.minHeight)
                    return false;
                if (childRange.maxWidth !== null && contentWidth > childRange.maxWidth)
                    return false;
                if (childRange.maxHeight !== null && contentHeight > childRange.maxHeight)
                    return false;
                // All tabs share the same content rectangle (hidden ones included).
                if (!this._solve(childNode, x, y + strip, contentWidth, contentHeight, layout, pins))
                    return false;
            }
            return true;
        }

        return false;
    },

    /**
     * Allocate [total] along a split axis. Entries in [pins] that are integers
     * are fixed exactly (and range checked); the remaining children share the
     * leftover space through their weights and ranges.
     */
    _allocateWithPins: function(total, weights, mins, maxs, pins)
    {
        if (!pins)
            return this.allocateAxis(total, weights, mins, maxs);

        var n = weights.length;
        var sizes = new Array(n);
        var used = 0;
        var active = [];
        for (var i = 0; i < n; i++)
        {
            if (Number.isInteger(pins[i]))
            {
                var pinned = pins[i];
                if (pinned < mins[i] || (maxs[i] !== null && pinned > maxs[i]))
                    return null;
                sizes[i] = pinned;
                used += pinned;
            }
            else
            {
                active.push(i);
            }
        }
        if (active.length === 0)
            return used === total ? sizes : null;

        var restTotal = total - used;
        var restWeights = active.map(function(idx) { return weights[idx]; });
        var restMins = active.map(function(idx) { return mins[idx]; });
        var restMaxs = active.map(function(idx) { return maxs[idx]; });
        var rest = this.allocateAxis(restTotal, restWeights, restMins, restMaxs);
        if (!rest) return null;
        active.forEach(function(idx, k) { sizes[idx] = rest[k]; });
        return sizes;
    },

    /**
     * Feasible interval of the subtree sitting on one side of a splitter bar,
     * measured on the split axis, including every nested splitter it contains.
     */
    subtreeAxisRange: function(node, horizontal)
    {
        var range = this.measureNode(node);
        return horizontal ?
            {min: range.minWidth, max: range.maxWidth} :
            {min: range.minHeight, max: range.maxHeight};
    }
};
