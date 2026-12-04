/**
 * TreeBuilder assembles DockNode hierarchies. Two entry points:
 *
 *  - buildDockTree(): a *hypothetical* tree describing the result of a dock
 *    operation, built by cloning the real nodes. It never mutates the real
 *    tree and creates no DOM, so the dock wheel can solve it for a preview.
 *  - buildGhostStateTree(): rebuilds a DOM-free ghost tree, reusing the real
 *    content elements, from a serialized state document so it can be validated
 *    and feasibility-checked before anything is committed.
 */
dockspawn.TreeBuilder = function(dockManager)
{
    this.dockManager = dockManager;
};

dockspawn.TreeBuilder.prototype = {
    constructor: dockspawn.TreeBuilder,

    /** Shallow clone of a node: same container, fresh child list and parent. */
    _cloneNode: function(node)
    {
        var clone = new dockspawn.DockNode(node.container);
        clone.children = [];
        // Carry the preference weights so previews solve with the real ratios.
        clone.weights = Array.isArray(node.weights) ? node.weights.slice() : null;
        clone.weightsInitialized = node.weightsInitialized === true;
        return clone;
    },

    /** Deep clone a subtree, sharing only the underlying containers. */
    _cloneTree: function(node)
    {
        var clone = this._cloneNode(node);
        for (var i = 0; i < node.children.length; i++)
        {
            var childClone = this._cloneTree(node.children[i]);
            childClone.parent = clone;
            clone.children.push(childClone);
        }
        return clone;
    },

    _findClone: function(root, original)
    {
        if (root.container === original.container) return root;
        for (var i = 0; i < root.children.length; i++)
        {
            var found = this._findClone(root.children[i], original);
            if (found) return found;
        }
        return null;
    },

    _fillType: function(node)
    {
        return node.container.containerType === 'fill' ? 'fill' : null;
    },

    /**
     * Build the hypothetical tree produced by docking [containerToDock] relative
     * to [referenceNode]. Direction is one of horizontal/vertical/fill and
     * insertBeforeReference picks the side. Returns the new root clone.
     */
    buildDockTree: function(referenceNode, containerToDock, direction, insertBeforeReference)
    {
        var model = this.dockManager.context.model;
        var rootClone = this._cloneTree(model.rootNode);
        var referenceClone = this._findClone(rootClone, referenceNode);
        if (!referenceClone)
            throw new dockspawn.Exception('Reference node is not part of the dock tree');

        var newNode = new dockspawn.DockNode(containerToDock);

        if (direction === 'fill')
        {
            // Filling a fill container simply adds another tab.
            if (referenceClone.container.containerType === 'fill')
            {
                newNode.parent = referenceClone;
                referenceClone.children.push(newNode);
                return {root: rootClone, newNode: newNode, activeContainer: containerToDock};
            }
        }
        else if (referenceClone.parent && this._fillType(referenceClone.parent))
        {
            // A panel inside a tab group docks as its whole group.
            referenceClone = referenceClone.parent;
        }

        if (referenceClone === rootClone)
        {
            var compositeContainer = this._createContainer(direction, [containerToDock, referenceClone.container]);
            var compositeNode = new dockspawn.DockNode(compositeContainer);
            if (insertBeforeReference)
            {
                this._attach(compositeNode, newNode);
                this._attach(compositeNode, referenceClone);
            }
            else
            {
                this._attach(compositeNode, referenceClone);
                this._attach(compositeNode, newNode);
            }
            return {root: compositeNode, newNode: newNode, activeContainer: containerToDock};
        }

        var parentClone = referenceClone.parent;
        if (parentClone.container.containerType === direction)
        {
            // Same orientation: insert as a sibling.
            if (insertBeforeReference)
                this._insertBefore(parentClone, referenceClone, newNode);
            else
                this._insertAfter(parentClone, referenceClone, newNode);
            return {root: rootClone, newNode: newNode, activeContainer: containerToDock};
        }

        // Wrap the reference in a fresh composite container.
        var wrapContainer = this._createContainer(direction, [containerToDock, referenceClone.container]);
        var wrapNode = new dockspawn.DockNode(wrapContainer);
        this._replaceChild(parentClone, referenceClone, wrapNode);
        if (insertBeforeReference)
        {
            this._attach(wrapNode, newNode);
            this._attach(wrapNode, referenceClone);
        }
        else
        {
            this._attach(wrapNode, referenceClone);
            this._attach(wrapNode, newNode);
        }
        return {root: rootClone, newNode: newNode, activeContainer: containerToDock};
    },

    _attach: function(parent, child)
    {
        child.parent = parent;
        parent.children.push(child);
    },

    _insertBefore: function(parent, reference, child)
    {
        var index = parent.children.indexOf(reference);
        child.parent = parent;
        parent.children.splice(index, 0, child);
    },

    _insertAfter: function(parent, reference, child)
    {
        var index = parent.children.indexOf(reference);
        child.parent = parent;
        parent.children.splice(index + 1, 0, child);
    },

    _replaceChild: function(parent, oldChild, newChild)
    {
        var index = parent.children.indexOf(oldChild);
        parent.children.splice(index, 1, newChild);
        newChild.parent = parent;
        oldChild.parent = undefined;
    },

    _createContainer: function(direction, childContainers)
    {
        // A ghost container carries only the information the constraint engine
        // reads (its type and dock manager). It must never build DOM, otherwise
        // computing a preview would detach the real container elements.
        return {
            containerType: direction,
            dockManager: this.dockManager,
            name: 'ghost_' + direction + '_' + (getNextId ? getNextId('ghost_') : ''),
            isGhost: true,
            ghostChildren: childContainers
        };
    },

    _ghostComposite: function(type)
    {
        return {
            containerType: type,
            dockManager: this.dockManager,
            isGhost: true,
            name: 'ghost_' + type + '_' + (typeof getNextId === 'function' ? getNextId('ghost_') : '')
        };
    },

    /**
     * Rebuild a *ghost* tree from a serialized document. Leaf nodes reuse the
     * live PanelContainers; composite nodes use DOM-free ghost containers so
     * the whole tree can be feasibility-checked before anything is committed.
     *
     * [knownPanels] maps element id -> live PanelContainer and [usedIds]
     * rejects a panel appearing more than once.
     */
    buildGhostStateTree: function(nodeInfo, knownPanels, usedIds)
    {
        if (!nodeInfo || typeof nodeInfo !== 'object')
            throw new dockspawn.Exception('Malformed state node');
        var type = nodeInfo.containerType;
        var state = nodeInfo.state || {};
        var childInfos = nodeInfo.children;
        if (!Array.isArray(childInfos))
            throw new dockspawn.Exception('State node children must be an array');

        var self = this;
        var childNodes = childInfos.map(function(childInfo)
        {
            return self.buildGhostStateTree(childInfo, knownPanels, usedIds);
        });

        var node;
        if (type === 'panel')
        {
            var id = state.element;
            if (typeof id !== 'string' || id === '')
                throw new dockspawn.Exception('Panel state requires an element id');
            if (usedIds.has(id))
                throw new dockspawn.Exception('Duplicate panel id in saved state: ' + id);
            var panel = knownPanels.get(id);
            if (!panel)
                throw new dockspawn.Exception('Unknown panel id in saved state: ' + id);
            usedIds.add(id);
            node = new dockspawn.DockNode(panel);
            node._livePanel = panel;
        }
        else if (type === 'horizontal' || type === 'vertical')
        {
            node = new dockspawn.DockNode(this._ghostComposite(type));
            var weights = state.weights;
            if (!Array.isArray(weights) || weights.length !== childNodes.length)
                throw new dockspawn.Exception('Split node weights must match its child count');
            weights.forEach(function(weight)
            {
                if (typeof weight !== 'number' || !isFinite(weight) || weight <= 0)
                    throw new dockspawn.Exception('Split weights must be positive finite numbers');
            });
            node.weights = weights.slice();
            node.weightsInitialized = true;
            node._restoredWeights = weights.slice();
        }
        else if (type === 'fill')
        {
            var isDocumentManager = state.documentManager === true;
            node = new dockspawn.DockNode(this._ghostComposite('fill'));
            node._isDocumentManager = isDocumentManager;
            var activeIndex = state.activeIndex;
            if (typeof activeIndex !== 'number' || !Number.isInteger(activeIndex))
                throw new dockspawn.Exception('Fill node requires an integer activeIndex');
            if (childNodes.length === 0)
            {
                if (!isDocumentManager)
                    throw new dockspawn.Exception('Only a document manager fill may be empty');
                if (activeIndex !== -1)
                    throw new dockspawn.Exception('Empty fill node must use activeIndex -1');
            }
            else if (activeIndex < 0 || activeIndex >= childNodes.length)
            {
                throw new dockspawn.Exception('Fill activeIndex is out of range');
            }
            node._restoredActiveIndex = activeIndex;
        }
        else
        {
            throw new dockspawn.Exception('Unknown container type in saved state: ' + type);
        }

        childNodes.forEach(function(child)
        {
            child.parent = node;
            node.children.push(child);
        });
        return node;
    }
};
