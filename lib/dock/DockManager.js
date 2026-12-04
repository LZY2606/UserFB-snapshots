/**
 * Dock manager manages all the dock panels in a hierarchy, similar to visual studio.
 * It owns a Html Div element inside which all panels are docked
 * Initially the document manager takes up the central space and acts as the root node
 *
 * In addition to the original behaviour it owns:
 *  - a constraint map (elementContent.id -> min/max width/height),
 *  - per split-node preference weights,
 *  - the constraint engine that solves every resize, drag and dock preview,
 *  - transactional dock operations: infeasible requests change nothing and
 *    return false.
 */

dockspawn.DockManager = function(element)
{
    if (element === undefined)
        throw new dockspawn.Exception("Invalid Dock Manager element provided");

    this.element = element;
    this.context = this.dockWheel = this.layoutEngine = this.mouseMoveHandler = undefined;
    this.layoutEventListeners = [];

    this._constraintMap = {};
    this._constraintEngine = new dockspawn.ConstraintEngine(this);
    this._treeBuilder = new dockspawn.TreeBuilder(this);
    this._lastLayout = null;
    this._rootWidth = 0;
    this._rootHeight = 0;
    this._panelRegistry = [];
    this._floatingDialogs = [];
};

dockspawn.DockManager.prototype.initialize = function()
{
    this.context = new dockspawn.DockManagerContext(this);
    var documentNode = new dockspawn.DockNode(this.context.documentManagerView);
    this.context.model.rootNode = documentNode;
    this.context.model.documentManagerNode = documentNode;
    this.setRootNode(this.context.model.rootNode);
    this.dockWheel = new dockspawn.DockWheel(this);
    this.layoutEngine = new dockspawn.DockLayoutEngine(this);

    // Lay out the empty document manager (this hides its unused tab strip).
    this.rebuildLayout(this.context.model.rootNode);

    // Resize the layout now that the constraint engine is available.
    this.resize(this.element.clientWidth, this.element.clientHeight);
};

dockspawn.DockManager.prototype._registerPanel = function(panel)
{
    if (this._panelRegistry.indexOf(panel) < 0)
        this._panelRegistry.push(panel);
};

dockspawn.DockManager.prototype._registerDialog = function(dialog)
{
    if (this._floatingDialogs.indexOf(dialog) < 0)
        this._floatingDialogs.push(dialog);
};

dockspawn.DockManager.prototype._unregisterDialog = function(dialog)
{
    var index = this._floatingDialogs.indexOf(dialog);
    if (index >= 0) this._floatingDialogs.splice(index, 1);
};

dockspawn.DockManager.prototype.rebuildLayout = function(node)
{
    var self = this;
    node.children.forEach(function(child) { self.rebuildLayout(child); });
    node.performLayout();
};

dockspawn.DockManager.prototype.invalidate = function()
{
    this.resize(this.element.clientWidth, this.element.clientHeight);
};

// ---------------------------------------------------------------------------
// Constraints
// ---------------------------------------------------------------------------

function isNonNegativeInteger(value)
{
    return typeof value === 'number' && Number.isInteger(value) && value >= 0;
}

/**
 * Configure outer-frame bounds keyed by PanelContainer.elementContent.id.
 * Any omitted field defaults to min 0 / max null (unbounded).
 * Returns false (and keeps the previous configuration and layout) when the
 * map is malformed or the current tree cannot satisfy the new constraints.
 */
dockspawn.DockManager.prototype.setConstraints = function(map)
{
    var candidate = this._validateConstraintMap(map);
    if (!candidate)
        return false;

    var previousMap = this._constraintMap;
    this._constraintMap = candidate;

    var layout = this._constraintEngine.solveTree(
        this.context.model.rootNode, this._rootWidth, this._rootHeight);
    if (!layout)
    {
        // Roll back before any DOM work happened.
        this._constraintMap = previousMap;
        return false;
    }

    this._applyLayout(this.context.model.rootNode, layout);
    return true;
};

dockspawn.DockManager.prototype._validateConstraintMap = function(map)
{
    if (!map || typeof map !== 'object' || Array.isArray(map))
        return null;

    var result = {};
    var keys = ['minWidth', 'maxWidth', 'minHeight', 'maxHeight'];
    for (var id in map)
    {
        if (!Object.prototype.hasOwnProperty.call(map, id))
            continue;
        var entry = map[id];
        if (!entry || typeof entry !== 'object' || Array.isArray(entry))
            return null;

        var normalized = {};
        for (var k = 0; k < keys.length; k++)
        {
            var key = keys[k];
            if (entry[key] === undefined || entry[key] === null)
            {
                normalized[key] = key.indexOf('max') === 0 ? null : 0;
                continue;
            }
            if (!isNonNegativeInteger(entry[key]))
                return null;
            normalized[key] = entry[key];
        }
        if (normalized.minWidth > (normalized.maxWidth === null ? Infinity : normalized.maxWidth))
            return null;
        if (normalized.minHeight > (normalized.maxHeight === null ? Infinity : normalized.maxHeight))
            return null;
        result[id] = normalized;
    }
    return result;
};

dockspawn.DockManager.prototype.getConstraints = function()
{
    return this._constraintMap;
};

// ---------------------------------------------------------------------------
// Split weights
// ---------------------------------------------------------------------------

/**
 * Set the preferred split-axis weights of a horizontal/vertical node.
 * The array length must equal the child count and every weight must be a
 * positive finite number.
 */
dockspawn.DockManager.prototype.setSplitWeights = function(node, weights)
{
    if (!node || !Array.isArray(weights) || weights.length !== node.children.length)
        return false;
    for (var i = 0; i < weights.length; i++)
    {
        if (typeof weights[i] !== 'number' || !isFinite(weights[i]) || weights[i] <= 0)
            return false;
    }
    node.weights = weights.slice();
    node.weightsInitialized = true;
    return true;
};

/**
 * Return the preference weights of a split node. Before a node has ever been
 * laid out, the current container sizes are used for the solve itself; the
 * first solved layout then locks the proportions via initializeWeights.
 * Clamping and resizing never rewrite a locked preference.
 */
dockspawn.DockManager.prototype.getNodeWeights = function(node)
{
    if (node.weightsInitialized && Array.isArray(node.weights) &&
        node.weights.length === node.children.length)
    {
        return node.weights;
    }

    var horizontal = node.container.containerType === 'horizontal';
    var derived = node.children.map(function(child)
    {
        var size = horizontal ? child.container.width : child.container.height;
        return size > 0 && isFinite(size) ? size : 1;
    });
    // Keep node.weights uninitialized until a real layout commits.
    return derived;
};

/**
 * Lock a split node's preferences from the sizes produced by a solved layout.
 * Zero-sized children are treated as weight 1. Existing preferences are kept
 * unless a structural change (dock/undock) changed the child count, in which
 * case the new proportions are locked once.
 */
dockspawn.DockManager.prototype.initializeWeights = function(node, sizes)
{
    if (node.weightsInitialized && Array.isArray(node.weights) &&
        node.weights.length === node.children.length)
    {
        return;
    }
    var weights = sizes.map(function(size)
    {
        return size > 0 && isFinite(size) ? size : 1;
    });
    node.weights = weights;
    node.weightsInitialized = true;
};

// ---------------------------------------------------------------------------
// Resize
// ---------------------------------------------------------------------------

dockspawn.DockManager.prototype.resize = function(width, height)
{
    if (!isNonNegativeInteger(width) || !isNonNegativeInteger(height))
        return false;

    var rootNode = this.context.model.rootNode;
    var layout = this._constraintEngine.solveTree(rootNode, width, height);
    if (!layout)
        return false;

    this.element.style.width = width + "px";
    this.element.style.height = height + "px";
    this._applyLayout(rootNode, layout);
    this._rootWidth = width;
    this._rootHeight = height;
    this._lastLayout = layout;
    return true;
};

dockspawn.DockManager.prototype._applyLayout = function(rootNode, layout)
{
    var self = this;
    function walk(node)
    {
        var rect = layout.get(node);
        node.container.resize(rect.width, rect.height);
        var type = node.container.containerType;
        if (type === 'horizontal' || type === 'vertical')
        {
            // Lock first-time preferences from the solved child proportions.
            var sizes = node.children.map(function(child)
            {
                var childRect = layout.get(child);
                return type === 'horizontal' ? childRect.width : childRect.height;
            });
            self.initializeWeights(node, sizes);
        }
        node.children.forEach(walk);
    }
    walk(rootNode);
    this._lastLayout = layout;
};

/** Last solved rectangle of a node, relative to the dock manager frame. */
dockspawn.DockManager.prototype.getNodeBounds = function(node)
{
    return this._lastLayout ? this._lastLayout.get(node) : undefined;
};

// ---------------------------------------------------------------------------
// Model swapping
// ---------------------------------------------------------------------------

/**
 * Reset the dock model . This happens when the state is loaded from json
 */
dockspawn.DockManager.prototype.setModel = function(model)
{
    removeNode(this.context.documentManagerView.containerElement);
    this.context.model = model;
    this.setRootNode(model.rootNode);

    this.rebuildLayout(model.rootNode);
    this.invalidate();
};

dockspawn.DockManager.prototype.setRootNode = function(node)
{
    if (this.context.model.rootNode)
    {
        // detach it from the dock manager's base element
    }

    // Attach the new node to the dock manager's base element and set as root node
    node.detachFromParent();
    this.context.model.rootNode = node;
    this.element.appendChild(node.container.containerElement);
};


dockspawn.DockManager.prototype.onDialogDragStarted = function(sender, e)
{
    this._registerDialog(sender);
    this.dockWheel.activeNode = this._findNodeOnPoint(e.pageX, e.pageY);
    this.dockWheel.activeDialog = sender;
    this.dockWheel.showWheel();
    if (this.mouseMoveHandler)
    {
        this.mouseMoveHandler.cancel();
        delete this.mouseMoveHandler;
    }
    this.mouseMoveHandler = new dockspawn.EventHandler(window, 'mousemove', this.onMouseMoved.bind(this));
};

dockspawn.DockManager.prototype.onDialogDragEnded = function(sender, e)
{
    if (this.mouseMoveHandler)
    {
        this.mouseMoveHandler.cancel();
        delete this.mouseMoveHandler;
    }
    this.dockWheel.onDialogDropped(sender);
    this.dockWheel.hideWheel();
    delete this.dockWheel.activeDialog;
};

dockspawn.DockManager.prototype.onMouseMoved = function(e)
{
    this.dockWheel.activeNode = this._findNodeOnPoint(e.clientX, e.clientY);
};

/**
 * Perform a DFS on the dock model's tree to find the
 * deepest level panel (i.e. the top-most non-overlapping panel)
 * that is under the mouse cursor
 * Retuns null if no node is found under this point
 */
dockspawn.DockManager.prototype._findNodeOnPoint = function(x, y)
{
    var stack = [];
    stack.push(this.context.model.rootNode);
    var bestMatch;

    while (stack.length > 0)
    {
        var topNode = stack.pop();

        if (isPointInsideNode(x, y, topNode))
        {
            // This node contains the point.
            bestMatch = topNode;

            // Keep looking future down
            [].push.apply(stack, topNode.children);
        }
    }
    return bestMatch;
};

// ---------------------------------------------------------------------------
// Dock wheel entry points
// ---------------------------------------------------------------------------

/** Dock the [dialog] to the left of the [referenceNode] node */
dockspawn.DockManager.prototype.dockDialogLeft = function(referenceNode, dialog)
{
    return this._requestDockDialog(referenceNode, dialog, "horizontal", true);
};

/** Dock the [dialog] to the right of the [referenceNode] node */
dockspawn.DockManager.prototype.dockDialogRight = function(referenceNode, dialog)
{
    return this._requestDockDialog(referenceNode, dialog, "horizontal", false);
};

/** Dock the [dialog] above the [referenceNode] node */
dockspawn.DockManager.prototype.dockDialogUp = function(referenceNode, dialog)
{
    return this._requestDockDialog(referenceNode, dialog, "vertical", true);
};

/** Dock the [dialog] below the [referenceNode] node */
dockspawn.DockManager.prototype.dockDialogDown = function(referenceNode, dialog)
{
    return this._requestDockDialog(referenceNode, dialog, "vertical", false);
};

/** Dock the [dialog] as a tab inside the [referenceNode] node */
dockspawn.DockManager.prototype.dockDialogFill = function(referenceNode, dialog)
{
    return this._requestDockDialog(referenceNode, dialog, "fill", false);
};

/** Dock the [container] to the left of the [referenceNode] node */
dockspawn.DockManager.prototype.dockLeft = function(referenceNode, container, ratio)
{
    return this._requestDockContainer(referenceNode, container, "horizontal", true, ratio);
};

/** Dock the [container] to the right of the [referenceNode] node */
dockspawn.DockManager.prototype.dockRight = function(referenceNode,  container, ratio)
{
    return this._requestDockContainer(referenceNode, container, "horizontal", false, ratio);
};

/** Dock the [container] above the [referenceNode] node */
dockspawn.DockManager.prototype.dockUp = function(referenceNode,  container, ratio)
{
    return this._requestDockContainer(referenceNode, container, "vertical", true, ratio);
};

/** Dock the [container] below the [referenceNode] node */
dockspawn.DockManager.prototype.dockDown = function(referenceNode,  container, ratio)
{
    return this._requestDockContainer(referenceNode, container, "vertical", false, ratio);
};

/** Dock the [container] as a tab inside the [referenceNode] node */
dockspawn.DockManager.prototype.dockFill = function(referenceNode, container)
{
    return this._requestDockContainer(referenceNode, container, "fill", false);
};

/**
 * Solve the tree that would result from a dock operation without touching the
 * real tree or the DOM. Returns the absolute rectangle the docked container
 * would occupy, or null when the candidate is infeasible.
 */
dockspawn.DockManager.prototype.previewDock = function(referenceNode, containerToDock, direction, insertBeforeReference)
{
    var built;
    try
    {
        built = this._treeBuilder.buildDockTree(referenceNode, containerToDock, direction, insertBeforeReference);
    }
    catch (e)
    {
        return null;
    }

    var width = this.element.clientWidth;
    var height = this.element.clientHeight;
    var layout = this._constraintEngine.solveTree(built.root, width, height);
    if (!layout)
        return null;

    var rect = layout.get(built.newNode);
    // Coordinates are relative to the dock manager frame, matching the preview
    // element's positioning context and the original getDockBounds contract.
    return {
        x: rect.x,
        y: rect.y,
        width: rect.width,
        height: rect.height
    };
};

dockspawn.DockManager.prototype._requestDockDialog = function(referenceNode, dialog, direction, insertBeforeReference)
{
    // Re-solve against the current root size and constraints; nothing cached
    // from the hover preview is trusted.
    var bounds = this.previewDock(referenceNode, dialog.panel, direction, insertBeforeReference);
    if (!bounds)
        return false;

    var panel = dialog.panel;
    panel.prepareForDocking();
    dialog.destroy();
    this._unregisterDialog(dialog);

    var newNode = this._commitDock(referenceNode, panel, direction, insertBeforeReference);
    this._refreshLayout();
    this.notifyOnDock(newNode);
    return true;
};

dockspawn.DockManager.prototype._requestDockContainer = function(referenceNode, container, direction, insertBeforeReference, ratio)
{
    var bounds = this.previewDock(referenceNode, container, direction, insertBeforeReference);
    if (!bounds)
        return false;

    if (container.containerType == "panel")
    {
        var panel = container;
        panel.prepareForDocking();
        removeNode(panel.elementPanel);
    }

    var newNode = this._commitDock(referenceNode, container, direction, insertBeforeReference);
    this._refreshLayout();
    if (ratio && newNode.parent &&
        (newNode.parent.container.containerType == "vertical" || newNode.parent.container.containerType == "horizontal"))
    {
        // A ratio supplied by legacy callers is expressed as a preference
        // weight on the freshly created split node.
        var parent = newNode.parent;
        var weights = parent.children.map(function(child)
        {
            return child === newNode ? ratio : Math.max(0, 1 - ratio);
        });
        this.setSplitWeights(parent, weights);
        this._refreshLayout();
    }
    this.notifyOnDock(newNode);
    return true;
};

/**
 * Apply the structural part of a dock operation to the real tree. The
 * feasibility of this exact structure has already been solved by previewDock.
 */
dockspawn.DockManager.prototype._commitDock = function(referenceNode, containerToDock, direction, insertBeforeReference)
{
    var model = this.context.model;
    var newNode = new dockspawn.DockNode(containerToDock);

    // A panel docked from inside a tab group represents the whole group.
    if (referenceNode.parent && referenceNode.parent.container.containerType == "fill")
        referenceNode = referenceNode.parent;

    if (direction == "fill" && referenceNode.container.containerType == "fill")
    {
        referenceNode.addChild(newNode);
        referenceNode.performLayout();
        referenceNode.container.setActiveChild(containerToDock);
        return newNode;
    }

    if (referenceNode === model.rootNode)
    {
        var compositeContainer = this._createDockContainer(direction, newNode, referenceNode);
        var compositeNode = new dockspawn.DockNode(compositeContainer);

        if (insertBeforeReference)
        {
            compositeNode.addChild(newNode);
            compositeNode.addChild(referenceNode);
        }
        else
        {
            compositeNode.addChild(referenceNode);
            compositeNode.addChild(newNode);
        }

        this.setRootNode(compositeNode);
        compositeNode.container.setActiveChild(containerToDock);
        return newNode;
    }

    var referenceParent = referenceNode.parent;
    if (referenceParent.container.containerType != direction)
    {
        // Replace the reference node with a new composite node.
        var wrapContainer = this._createDockContainer(direction, newNode, referenceNode);
        var wrapNode = new dockspawn.DockNode(wrapContainer);

        referenceParent.addChildAfter(referenceNode, wrapNode);
        referenceNode.detachFromParent();
        removeNode(referenceNode.container.containerElement);

        if (insertBeforeReference)
        {
            wrapNode.addChild(newNode);
            wrapNode.addChild(referenceNode);
        }
        else
        {
            wrapNode.addChild(referenceNode);
            wrapNode.addChild(newNode);
        }

        referenceParent.performLayout();
        wrapNode.performLayout();
        wrapNode.container.setActiveChild(containerToDock);
    }
    else
    {
        // Same orientation: the new node becomes a sibling.
        if (insertBeforeReference)
            referenceParent.addChildBefore(referenceNode, newNode);
        else
            referenceParent.addChildAfter(referenceNode, newNode);
        referenceParent.performLayout();
        referenceParent.container.setActiveChild(containerToDock);
    }

    return newNode;
};

dockspawn.DockManager.prototype._createDockContainer = function(containerType, newNode, referenceNode)
{
    if (containerType == "horizontal")
        return new dockspawn.HorizontalDockContainer(this, [newNode.container, referenceNode.container]);
    if (containerType == "vertical")
        return new dockspawn.VerticalDockContainer(this, [newNode.container, referenceNode.container]);
    if (containerType == "fill")
        return new dockspawn.FillDockContainer(this);
    throw new dockspawn.Exception("Failed to create dock container of type: " + containerType);
};

dockspawn.DockManager.prototype._refreshLayout = function()
{
    this.rebuildLayout(this.context.model.rootNode);
    this.resize(this._rootWidth, this._rootHeight);
};

// ---------------------------------------------------------------------------
// Splitter drag
// ---------------------------------------------------------------------------

/**
 * Apply one splitter drag increment. The movement is clamped to the feasible
 * interval of the two subtrees (propagated through the whole tree) and the
 * solved layout is re-applied without touching the stored preferences.
 * Returns true when the layout changed.
 */
dockspawn.DockManager.prototype.dragSplitter = function(splitterBar, dx, dy)
{
    var previousNode = this._findNodeFromContainer(splitterBar.previousContainer);
    var splitNode = previousNode.parent;
    var horizontal = !splitterBar.stackedVertical;
    var index = splitNode.children.indexOf(previousNode);
    var delta = horizontal ? dx : dy;
    if (delta === 0)
        return false;

    var leftRange = this._constraintEngine.subtreeAxisRange(splitNode.children[index], horizontal);
    var rightRange = this._constraintEngine.subtreeAxisRange(splitNode.children[index + 1], horizontal);
    var currentLeft = horizontal ?
        splitterBar.previousContainer.width : splitterBar.previousContainer.height;
    var currentRight = horizontal ?
        splitterBar.nextContainer.width : splitterBar.nextContainer.height;

    var minDelta = leftRange.min - currentLeft;
    var maxDelta = leftRange.max === null ? Infinity : leftRange.max - currentLeft;
    // The right subtree gives R0 - Rmax <= delta <= R0 - Rmin.
    var rightLower = rightRange.max === null ? -Infinity : currentRight - rightRange.max;
    var rightUpper = currentRight - rightRange.min;
    minDelta = Math.max(minDelta, rightLower);
    maxDelta = Math.min(maxDelta, rightUpper);

    var clamped = Math.max(minDelta, Math.min(maxDelta, delta));
    if (clamped === 0)
        return false;

    var targetLeft = currentLeft + clamped;
    var targetRight = currentRight - clamped;
    if (targetLeft < 0 || targetRight < 0)
        return false;

    var pins = new Array(splitNode.children.length).fill(null);
    pins[index] = targetLeft;
    pins[index + 1] = targetRight;
    var pinMap = new Map();
    pinMap.set(splitNode, pins);

    var layout = this._constraintEngine.solveTree(
        this.context.model.rootNode, this._rootWidth, this._rootHeight, pinMap);
    if (!layout)
        return false;

    this._applyLayout(this.context.model.rootNode, layout);
    splitterBar._dragNode = splitNode;
    splitterBar._dragIndex = index;
    splitterBar._dragLeft = targetLeft;
    splitterBar._dragRight = targetRight;
    return true;
};

/** Persist the preferences produced by a finished splitter drag. */
dockspawn.DockManager.prototype.commitSplitterDrag = function(splitterBar)
{
    if (!splitterBar._dragNode)
        return false;
    var node = splitterBar._dragNode;
    var weights = this.getNodeWeights(node).slice();
    weights[splitterBar._dragIndex] = splitterBar._dragLeft;
    weights[splitterBar._dragIndex + 1] = splitterBar._dragRight;
    node.weights = weights;
    node.weightsInitialized = true;
    splitterBar._dragNode = null;
    splitterBar._dragIndex = null;
    splitterBar._dragLeft = null;
    splitterBar._dragRight = null;
    return true;
};

// ---------------------------------------------------------------------------
// Undocking
// ---------------------------------------------------------------------------

/**
 * Undocks a panel and converts it into a floating dialog window
 * It is assumed that only leaf nodes (panels) can be undocked
 */
dockspawn.DockManager.prototype.requestUndockToDialog = function(container, event, dragOffset)
{
    var node = this._findNodeFromContainer(container);
    this.layoutEngine.undock(node);

    // Create a new dialog window for the undocked panel
    var dialog = new dockspawn.Dialog(node.container, this);
    this._registerDialog(dialog);

    // Adjust the relative position
    var dialogWidth = dialog.elementDialog.clientWidth;
    if (dragOffset.x > dialogWidth)
        dragOffset.x = 0.75 * dialogWidth;
    dialog.setPosition(
        event.clientX - dragOffset.x,
        event.clientY - dragOffset.y);
    dialog.draggable.onMouseDown(event);

    return dialog;
};

/** Undocks a panel and converts it into a floating dialog window
 * It is assumed that only leaf nodes (panels) can be undocked
 */
dockspawn.DockManager.prototype.requestUndock = function(container)
{
    var node = this._findNodeFromContainer(container);
    this.layoutEngine.undock(node);
};

/**
 * Removes a dock container from the dock layout hierarcy
 * Returns the node that was removed from the dock tree
 */
dockspawn.DockManager.prototype.requestRemove = function(container)
{
    var node = this._findNodeFromContainer(container);
    var parent = node.parent;
    node.detachFromParent();
    if (parent)
        this.rebuildLayout(parent);
    this.invalidate();
    return node;
};

/** Finds the node that owns the specified [container] */
dockspawn.DockManager.prototype._findNodeFromContainer = function(container)
{
    var stack = [];
    stack.push(this.context.model.rootNode);

    while (stack.length > 0)
    {
        var topNode = stack.pop();

        if (topNode.container === container)
            return topNode;
        [].push.apply(stack, topNode.children);
    }

    throw new dockspawn.Exception("Cannot find dock node belonging to the element");
};

dockspawn.DockManager.prototype.addLayoutListener = function(listener)
{
    this.layoutEventListeners.push(listener);
};

dockspawn.DockManager.prototype.removeLayoutListener = function(listener)
{
    this.layoutEventListeners.splice(this.layoutEventListeners.indexOf(listener), 1);
};

dockspawn.DockManager.prototype.suspendLayout = function()
{
    var self = this;
    this.layoutEventListeners.forEach(function(listener) {
		if (listener.onSuspendLayout) listener.onSuspendLayout(self);
	});
};

dockspawn.DockManager.prototype.resumeLayout = function()
{
    var self = this;
    this.layoutEventListeners.forEach(function(listener) {
		if (listener.onResumeLayout) listener.onResumeLayout(self);
	});
};

dockspawn.DockManager.prototype.notifyOnDock = function(dockNode)
{
    var self = this;
    this.layoutEventListeners.forEach(function(listener) {
		if (listener.onDock) {
			listener.onDock(self, dockNode);
		}
	});
};

dockspawn.DockManager.prototype.notifyOnUnDock = function(dockNode)
{
    var self = this;
    this.layoutEventListeners.forEach(function(listener) {
		if (listener.onUndock) {
			listener.onUndock(self, dockNode);
		}
	});
};

// ---------------------------------------------------------------------------
// Serialization
// ---------------------------------------------------------------------------

dockspawn.DockManager.prototype.saveState = function()
{
    var tree = this._serializeNode(this.context.model.rootNode);
    return JSON.stringify({version: 1, tree: tree});
};

dockspawn.DockManager.prototype._serializeNode = function(node)
{
    var self = this;
    var type = node.container.containerType;
    var state = {};
    var children = node.children.map(function(child) { return self._serializeNode(child); });

    if (type === 'panel')
    {
        state.element = node.container.elementContent.id;
    }
    else if (type === 'horizontal' || type === 'vertical')
    {
        state.weights = this.getNodeWeights(node).slice();
    }
    else if (type === 'fill')
    {
        if (node.container.containerType === 'fill' && node.container.tabHost &&
            node.container.element.classList.contains('document-manager'))
        {
            state.documentManager = true;
        }
        if (node.children.length === 0)
        {
            state.activeIndex = -1;
        }
        else
        {
            var activeContainer = node.container.tabHost.activeTab ?
                node.container.tabHost.activeTab.container : null;
            var activeIndex = node.children.findIndex(function(child)
            {
                return child.container === activeContainer;
            });
            state.activeIndex = activeIndex < 0 ? 0 : activeIndex;
        }
    }

    return {containerType: type, state: state, children: children};
};

/**
 * Rebuild the tree from a serialized document and solve it at the current
 * root size. Any malformed or infeasible document returns false without
 * touching the current tree, floating dialogs or DOM.
 */
dockspawn.DockManager.prototype.loadState = function(json)
{
    var documentInfo;
    try
    {
        documentInfo = JSON.parse(json);
    }
    catch (e)
    {
        return false;
    }

    if (!documentInfo || documentInfo.version !== 1 || !documentInfo.tree)
        return false;

    var knownPanels = new Map();
    this._panelRegistry.forEach(function(panel)
    {
        knownPanels.set(panel.elementContent.id, panel);
    });

    var ghostRoot;
    try
    {
        ghostRoot = this._treeBuilder.buildGhostStateTree(documentInfo.tree, knownPanels, new Set());
    }
    catch (e)
    {
        return false;
    }

    var layout = this._constraintEngine.solveTree(ghostRoot, this._rootWidth, this._rootHeight);
    if (!layout)
        return false;

    // The document is valid and feasible: commit it to real containers.
    var committedRoot = this._materializeStateTree(ghostRoot);
    var previousModel = this.context.model;
    var previousDocumentView = this.context.documentManagerView;
    this.context.model = new dockspawn.DockModel();
    this.context.model.rootNode = committedRoot;

    // Recover the document manager wherever it sits in the restored tree.
    var documentNode = this._findDocumentManagerNode(committedRoot);
    this.context.model.documentManagerNode = documentNode;
    this.context.documentManagerView = documentNode ? documentNode.container : previousDocumentView;

    removeNode(previousModel.rootNode.container.containerElement);
    this.setRootNode(committedRoot);
    // Build the real DOM (tab pages, splitter bars) before restoring the
    // active tab selection, otherwise the tab host has no pages to select.
    this.rebuildLayout(committedRoot);
    this._restoreStateDetails(ghostRoot, committedRoot);
    var applied = this.resize(this._rootWidth, this._rootHeight);
    if (!applied)
    {
        // Extremely defensive: the ghost solve already proved feasibility.
        this.context.model = previousModel;
        this.context.documentManagerView = previousDocumentView;
        return false;
    }
    return true;
};

/** Locate the document manager fill node inside a restored tree, or null. */
dockspawn.DockManager.prototype._findDocumentManagerNode = function(node)
{
    if (node.container.containerType === 'fill' &&
        node.container.element.classList.contains('document-manager'))
        return node;
    for (var i = 0; i < node.children.length; i++)
    {
        var found = this._findDocumentManagerNode(node.children[i]);
        if (found) return found;
    }
    return null;
};

/** Walk the committed tree restoring weights and active tab selections. */
dockspawn.DockManager.prototype._restoreStateDetails = function(ghostNode, realNode)
{
    var self = this;
    if (Array.isArray(ghostNode._restoredWeights))
    {
        realNode.weights = ghostNode._restoredWeights.slice();
        realNode.weightsInitialized = true;
    }
    if (ghostNode._restoredActiveIndex !== undefined && realNode.children.length > 0)
        realNode.container.setActiveChild(realNode.children[ghostNode._restoredActiveIndex].container);
    ghostNode.children.forEach(function(child, i)
    {
        self._restoreStateDetails(child, realNode.children[i]);
    });
};

/** Build real containers (and their DOM) from a validated ghost state tree. */
dockspawn.DockManager.prototype._materializeStateTree = function(ghostNode)
{
    var self = this;
    var childNodes = ghostNode.children.map(function(child)
    {
        return self._materializeStateTree(child);
    });
    var childContainers = childNodes.map(function(child) { return child.container; });

    var container;
    var type = ghostNode.container.containerType;
    if (type === 'panel')
    {
        container = ghostNode._livePanel;
        // A panel currently floating is being docked by the restore, so its
        // dialog must be consumed instead of left wrapping the same frame.
        if (container.floatingDialog)
        {
            var dialog = container.floatingDialog;
            dialog.destroy();
            this._unregisterDialog(dialog);
        }
    }
    else if (type === 'horizontal')
    {
        container = new dockspawn.HorizontalDockContainer(this, childContainers);
    }
    else if (type === 'vertical')
    {
        container = new dockspawn.VerticalDockContainer(this, childContainers);
    }
    else if (type === 'fill')
    {
        container = ghostNode._isDocumentManager ?
            new dockspawn.DocumentManagerContainer(this) :
            new dockspawn.FillDockContainer(this);
    }
    else
    {
        throw new dockspawn.Exception('Unknown container type in saved state: ' + type);
    }

    var node = new dockspawn.DockNode(container);
    childNodes.forEach(function(child)
    {
        child.parent = node;
        node.children.push(child);
    });
    return node;
};

//typedef void LayoutEngineDockFunction(dockspawn.DockNode referenceNode, dockspawn.DockNode newNode);

/**
* The Dock Manager notifies the listeners of layout changes so client containers that have
* costly layout structures can detach and reattach themself to avoid reflow
*/
//abstract class LayoutEventListener {
//void onSuspendLayout(dockspawn.DockManager dockManager);
//void onResumeLayout(dockspawn.DockManager dockManager);
//}
