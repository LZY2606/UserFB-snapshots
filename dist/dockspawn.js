(function()
{
    dockspawn = {version: "0.0.2"};
/**
 * A tab handle represents the tab button on the tab strip
 */
dockspawn.TabHandle = function(parent)
{
    this.parent = parent;
    var undockHandler = dockspawn.TabHandle.prototype._performUndock.bind(this);
    this.elementBase = document.createElement('div');
    this.elementText = document.createElement('div');
    this.elementCloseButton = document.createElement('div');
    this.elementBase.classList.add("tab-handle");
    this.elementBase.classList.add("disable-selection"); // Disable text selection
    this.elementText.classList.add("tab-handle-text");
    this.elementCloseButton.classList.add("tab-handle-close-button");
    this.elementBase.appendChild(this.elementText);
    if (this.parent.host.displayCloseButton)
        this.elementBase.appendChild(this.elementCloseButton);

    this.parent.host.tabListElement.appendChild(this.elementBase);

    var panel = parent.container;
    var title = panel.getRawTitle();
    this.elementText.innerHTML = title;

    // Set the close button text (font awesome)
    var closeIcon = "icon-remove-sign";
    this.elementCloseButton.innerHTML = '<i class="' + closeIcon + '"></i>';

    this._bringToFront(this.elementBase);

    this.undockInitiator = new dockspawn.UndockInitiator(this.elementBase, undockHandler);
    this.undockInitiator.enabled = true;

    this.mouseClickHandler = new dockspawn.EventHandler(this.elementBase, 'click', this.onMouseClicked.bind(this));                     // Button click handler for the tab handle
    this.closeButtonHandler = new dockspawn.EventHandler(this.elementCloseButton, 'mousedown', this.onCloseButtonClicked.bind(this));   // Button click handler for the close button

    this.zIndexCounter = 1000;
};

dockspawn.TabHandle.prototype.updateTitle = function()
{
    if (this.parent.container instanceof dockspawn.PanelContainer)
    {
        var panel = this.parent.container;
        var title = panel.getRawTitle();
        this.elementText.innerHTML = title;
    }
};

dockspawn.TabHandle.prototype.destroy = function()
{
    this.mouseClickHandler.cancel();
    this.closeButtonHandler.cancel();
    removeNode(this.elementBase);
    removeNode(this.elementCloseButton);
    delete this.elementBase;
    delete this.elementCloseButton;
};

dockspawn.TabHandle.prototype._performUndock = function(e, dragOffset)
{
    if (this.parent.container.containerType == "panel")
    {
        this.undockInitiator.enabled = false;
        var panel = this.parent.container;
        return panel.performUndockToDialog(e, dragOffset);
    }
    else
        return null;
};

dockspawn.TabHandle.prototype.onMouseClicked = function()
{
    this.parent.onSelected();
};

dockspawn.TabHandle.prototype.onCloseButtonClicked = function()
{
    // If the page contains a panel element, undock it and destroy it
    if (this.parent.container.containerType == "panel")
    {
        this.undockInitiator.enabled = false;
        var panel = this.parent.container;
        panel.performUndock();
    }
};

dockspawn.TabHandle.prototype.setSelected = function(selected)
{
    var selectedClassName = "tab-handle-selected";
    if (selected)
        this.elementBase.classList.add(selectedClassName);
    else
        this.elementBase.classList.remove(selectedClassName);
};

dockspawn.TabHandle.prototype.setZIndex = function(zIndex)
{
    this.elementBase.style.zIndex = zIndex;
};

dockspawn.TabHandle.prototype._bringToFront = function(element)
{
    element.style.zIndex = this.zIndexCounter;
    this.zIndexCounter++;
};

/**
 * Tab Host control contains tabs known as TabPages.
 * The tab strip can be aligned in different orientations
 */
dockspawn.TabHost = function(tabStripDirection, displayCloseButton)
{
    /**
     * Create a tab host with the tab strip aligned in the [tabStripDirection] direciton
     * Only dockspawn.TabHost.DIRECTION_BOTTOM and dockspawn.TabHost.DIRECTION_TOP are supported
     */
    if (tabStripDirection === undefined)
        tabStripDirection = dockspawn.TabHost.DIRECTION_BOTTOM;
    if (displayCloseButton === undefined)
        displayCloseButton = false;

    this.tabStripDirection = tabStripDirection;
    this.displayCloseButton = displayCloseButton;           // Indicates if the close button next to the tab handle should be displayed
    this.pages = [];
    this.hostElement = document.createElement('div');       // The main tab host DOM element
    this.tabListElement = document.createElement('div');    // Hosts the tab handles
    this.separatorElement = document.createElement('div');  // A seperator line between the tabs and content
    this.contentElement = document.createElement('div');    // Hosts the active tab content
    this.createTabPage = this._createDefaultTabPage;        // Factory for creating tab pages

    if (this.tabStripDirection == dockspawn.TabHost.DIRECTION_BOTTOM)
    {
        this.hostElement.appendChild(this.contentElement);
        this.hostElement.appendChild(this.separatorElement);
        this.hostElement.appendChild(this.tabListElement);
    }
    else if (this.tabStripDirection == dockspawn.TabHost.DIRECTION_TOP)
    {
        this.hostElement.appendChild(this.tabListElement);
        this.hostElement.appendChild(this.separatorElement);
        this.hostElement.appendChild(this.contentElement);
    }
    else
        throw new dockspawn.Exception("Only top and bottom tab strip orientations are supported");

    this.hostElement.classList.add("tab-host");
    this.tabListElement.classList.add("tab-handle-list-container");
    this.separatorElement.classList.add("tab-handle-content-seperator");
    this.contentElement.classList.add("tab-content");
};

// constants
dockspawn.TabHost.DIRECTION_TOP = 0;
dockspawn.TabHost.DIRECTION_BOTTOM = 1;
dockspawn.TabHost.DIRECTION_LEFT = 2;
dockspawn.TabHost.DIRECTION_RIGHT = 3;

dockspawn.TabHost.prototype._createDefaultTabPage = function(tabHost, container)
{
    return new dockspawn.TabPage(tabHost, container);
};

dockspawn.TabHost.prototype.setActiveTab = function(container)
{
    var self = this;
    this.pages.forEach(function(page)
    {
        if (page.container === container)
        {
            self.onTabPageSelected(page);
            return;
        }
    });
};

dockspawn.TabHost.prototype.resize = function(width, height)
{
    this.hostElement.style.width = width + "px";
    this.hostElement.style.height = height + "px";

    var tabHeight = this.tabListElement.clientHeight;
    var separatorHeight = this.separatorElement.clientHeight;
    var contentHeight = height - tabHeight - separatorHeight;
    this.contentElement.style.height = contentHeight + "px";

    if (this.activeTab)
        this.activeTab.resize(width, contentHeight);
};

dockspawn.TabHost.prototype.performLayout = function(children)
{
    // Destroy all existing tab pages
    this.pages.forEach(function(tab)
    {
        tab.destroy();
    });
    this.pages.length = 0;

    var oldActiveTab = this.activeTab;
    delete this.activeTab;

    var childPanels = children.filter(function(child)
    {
        return child.containerType == "panel";
    });

    if (childPanels.length > 0)
    {
        // Rebuild new tab pages
        var self = this;
        childPanels.forEach(function(child)
        {
            var page = self.createTabPage(self, child);
            self.pages.push(page);

            // Restore the active selected tab
            if (oldActiveTab && page.container === oldActiveTab.container)
                self.activeTab = page;
        });
        this._setTabHandlesVisible(true);
    }
    else
        // Do not show an empty tab handle host with zero tabs
        this._setTabHandlesVisible(false);

    if (this.activeTab)
        this.onTabPageSelected(this.activeTab);
};

dockspawn.TabHost.prototype._setTabHandlesVisible = function(visible)
{
    this.tabListElement.style.display = visible ? "block" : "none";
    this.separatorElement.style.display = visible ? "block" : "none";
};

dockspawn.TabHost.prototype.onTabPageSelected = function(page)
{
    this.activeTab = page;
    this.pages.forEach(function(tabPage)
    {
        var selected = (tabPage === page);
        tabPage.setSelected(selected);
    });

    // adjust the zIndex of the tabs to have proper shadow/depth effect
    var zIndexDelta = 1;
    var zIndex = 1000;
    this.pages.forEach(function(tabPage)
    {
        tabPage.handle.setZIndex(zIndex);
        var selected = (tabPage == page);
        if (selected)
            zIndexDelta = -1;
        zIndex += zIndexDelta;
    });

    // If a callback is defined, then notify it of this event
    //if (this.onTabChanged)
    //    this.onTabChanged(this, page);
};



dockspawn.TabPage = function(host, container)
{
    if (arguments.length == 0)
        return;

    this.selected = false;
    this.host = host;
    this.container = container;

    this.handle = new dockspawn.TabHandle(this);
    this.containerElement = container.containerElement;

    if (container instanceof dockspawn.PanelContainer)
    {
        var panel = container;
        panel.onTitleChanged = this.onTitleChanged.bind(this);
    }
};

dockspawn.TabPage.prototype.onTitleChanged = function(sender, title)
{
    this.handle.updateTitle();
};

dockspawn.TabPage.prototype.destroy = function()
{
    this.handle.destroy();

    if (this.container instanceof dockspawn.PanelContainer)
    {
        var panel = this.container;
        delete panel.onTitleChanged;
    }
};

dockspawn.TabPage.prototype.onSelected = function()
{
    this.host.onTabPageSelected(this);
};

dockspawn.TabPage.prototype.setSelected = function(flag)
{
    this.selected = flag;
    this.handle.setSelected(flag);

    if (this.selected)
    {
        this.host.contentElement.appendChild(this.containerElement);
        // force a resize again
        var width = this.host.contentElement.clientWidth;
        var height = this.host.contentElement.clientHeight;
        this.container.resize(width, height);
    }
    else
        removeNode(this.containerElement);
};

dockspawn.TabPage.prototype.resize = function(width, height)
{
    this.container.resize(width, height);
};


dockspawn.Dialog = function(panel, dockManager)
{
    this.panel = panel;
    this.zIndexCounter = 1000;
    this.dockManager = dockManager;
    this.eventListener = dockManager;
    this._initialize();
};

dockspawn.Dialog.fromElement = function(id, dockManager)
{
    return new dockspawn.Dialog(new dockspawn.PanelContainer(document.getElementById(id), dockManager), dockManager);
};

dockspawn.Dialog.prototype._initialize = function()
{
    this.panel.floatingDialog = this;
    this.elementDialog = document.createElement('div');
    this.elementDialog.appendChild(this.panel.elementPanel);
    this.draggable = new dockspawn.DraggableContainer(this, this.panel, this.elementDialog, this.panel.elementTitle);
    this.resizable = new dockspawn.ResizableContainer(this, this.draggable, this.draggable.topLevelElement);

    document.body.appendChild(this.elementDialog);
    this.elementDialog.classList.add("dialog-floating");
    this.elementDialog.classList.add("rounded-corner-top");
    this.panel.elementTitle.classList.add("rounded-corner-top");

    this.mouseDownHandler = new dockspawn.EventHandler(this.elementDialog, 'mousedown', this.onMouseDown.bind(this));
    this.resize(this.panel.elementPanel.clientWidth, this.panel.elementPanel.clientHeight);
    this.bringToFront();
};

dockspawn.Dialog.prototype.setPosition = function(x, y)
{
    this.elementDialog.style.left = x + "px";
    this.elementDialog.style.top = y + "px";
};

dockspawn.Dialog.prototype.onMouseDown = function(e)
{
    this.bringToFront();
};

dockspawn.Dialog.prototype.destroy = function()
{
    if (this.mouseDownHandler)
    {
        this.mouseDownHandler.cancel();
        delete this.mouseDownHandler;
    }
    this.elementDialog.classList.remove("rounded-corner-top");
    this.panel.elementTitle.classList.remove("rounded-corner-top");
    removeNode(this.elementDialog);
    this.draggable.removeDecorator();
    removeNode(this.panel.elementPanel);
    // Go through the accessor so the panel re-enables undocking. A bare
    // `delete` would only remove an own property and leave the prototype
    // getter returning the destroyed dialog.
    this.panel.floatingDialog = undefined;
};

dockspawn.Dialog.prototype.resize = function(width, height)
{
    this.resizable.resize(width, height);
};

dockspawn.Dialog.prototype.setTitle = function(title)
{
    this.panel.setTitle(title);
};

dockspawn.Dialog.prototype.setTitleIcon = function(iconName)
{
    this.panel.setTitleIcon(iconName);
};

dockspawn.Dialog.prototype.bringToFront = function()
{
    this.elementDialog.style.zIndex = this.zIndexCounter++;
};


dockspawn.DraggableContainer = function(dialog, delegate, topLevelElement, dragHandle)
{
    this.dialog = dialog;
    this.delegate = delegate;
    this.containerElement = delegate.containerElement;
    this.dockManager = delegate.dockManager;
    this.topLevelElement = topLevelElement;
    this.containerType = delegate.containerType;
    this.mouseDownHandler = new dockspawn.EventHandler(dragHandle, 'mousedown', this.onMouseDown.bind(this));
    this.topLevelElement.style.marginLeft = topLevelElement.offsetLeft + "px";
    this.topLevelElement.style.marginTop = topLevelElement.offsetTop + "px";
    this.minimumAllowedChildNodes = delegate.minimumAllowedChildNodes;
};

dockspawn.DraggableContainer.prototype.destroy = function()
{
    this.removeDecorator();
    this.delegate.destroy();
};

dockspawn.DraggableContainer.prototype.saveState = function(state)
{
    this.delegate.saveState(state);
};

dockspawn.DraggableContainer.prototype.loadState = function(state)
{
    this.delegate.loadState(state);
};

dockspawn.DraggableContainer.prototype.setActiveChild = function(child)
{
};

Object.defineProperty(dockspawn.DraggableContainer.prototype, "width", {
    get: function() { return this.delegate.width; }
});

Object.defineProperty(dockspawn.DraggableContainer.prototype, "height", {
    get: function() { return this.delegate.height; }
});

dockspawn.DraggableContainer.prototype.name = function(value)
{
    if (value)
        this.delegate.name = value;
    return this.delegate.name;
};

dockspawn.DraggableContainer.prototype.resize = function(width, height)
{
    this.delegate.resize(width, height);
};

dockspawn.DraggableContainer.prototype.performLayout = function(children)
{
    this.delegate.performLayout(children);
};

dockspawn.DraggableContainer.prototype.removeDecorator = function()
{
    if (this.mouseDownHandler)
    {
        this.mouseDownHandler.cancel();
        delete this.mouseDownHandler;
    }
};

dockspawn.DraggableContainer.prototype.onMouseDown = function(event)
{
    this._startDragging(event);
    this.previousMousePosition = { x: event.pageX, y: event.pageY };
    if (this.mouseMoveHandler)
    {
        this.mouseMoveHandler.cancel();
        delete this.mouseMoveHandler;
    }
    if (this.mouseUpHandler)
    {
        this.mouseUpHandler.cancel();
        delete this.mouseUpHandler;
    }

    this.mouseMoveHandler = new dockspawn.EventHandler(window, 'mousemove', this.onMouseMove.bind(this));
    this.mouseUpHandler = new dockspawn.EventHandler(window, 'mouseup', this.onMouseUp.bind(this));
};

dockspawn.DraggableContainer.prototype.onMouseUp = function(event)
{
    this._stopDragging(event);
    this.mouseMoveHandler.cancel();
    delete this.mouseMoveHandler;
    this.mouseUpHandler.cancel();
    delete this.mouseUpHandler;
};

dockspawn.DraggableContainer.prototype._startDragging = function(event)
{
    if (this.dialog.eventListener)
        this.dialog.eventListener.onDialogDragStarted(this.dialog, event);
    document.body.classList.add("disable-selection");
};

dockspawn.DraggableContainer.prototype._stopDragging = function(event)
{
    if (this.dialog.eventListener)
        this.dialog.eventListener.onDialogDragEnded(this.dialog, event);
    document.body.classList.remove("disable-selection");
};

dockspawn.DraggableContainer.prototype.onMouseMove = function(event)
{
    var currentMousePosition = new Point(event.pageX, event.pageY);
    var dx = Math.floor(currentMousePosition.x - this.previousMousePosition.x);
    var dy = Math.floor(currentMousePosition.y - this.previousMousePosition.y);
    this._performDrag(dx, dy);
    this.previousMousePosition = currentMousePosition;
};

dockspawn.DraggableContainer.prototype._performDrag = function(dx, dy)
{
    var left = dx + getPixels(this.topLevelElement.style.marginLeft);
    var top = dy + getPixels(this.topLevelElement.style.marginTop);
    this.topLevelElement.style.marginLeft = left + "px";
    this.topLevelElement.style.marginTop = top + "px";
};

/**
 * Decorates a dock container with resizer handles around its base element
 * This enables the container to be resized from all directions
 */
dockspawn.ResizableContainer = function(dialog, delegate, topLevelElement)
{
    this.dialog = dialog;
    this.delegate = delegate;
    this.containerElement = delegate.containerElement;
    this.dockManager = delegate.dockManager;
    this.topLevelElement = topLevelElement;
    this.containerType = delegate.containerType;
    this.topLevelElement.style.marginLeft = this.topLevelElement.offsetLeft + "px";
    this.topLevelElement.style.marginTop = this.topLevelElement.offsetTop + "px";
    this.minimumAllowedChildNodes = delegate.minimumAllowedChildNodes;
    this._buildResizeHandles();
    this.readyToProcessNextResize = true;
};

dockspawn.ResizableContainer.prototype.setActiveChild = function(child)
{
};

dockspawn.ResizableContainer.prototype._buildResizeHandles = function()
{
    this.resizeHandles = [];
//    this._buildResizeHandle(true, false, true, false); // Dont need the corner resizer near the close button
    this._buildResizeHandle(false, true, true, false);
    this._buildResizeHandle(true, false, false, true);
    this._buildResizeHandle(false, true, false, true);

    this._buildResizeHandle(true, false, false, false);
    this._buildResizeHandle(false, true, false, false);
    this._buildResizeHandle(false, false, true, false);
    this._buildResizeHandle(false, false, false, true);
};

dockspawn.ResizableContainer.prototype._buildResizeHandle = function(east, west, north, south)
{
    var handle = new ResizeHandle();
    handle.east = east;
    handle.west = west;
    handle.north = north;
    handle.south = south;

    // Create an invisible div for the handle
    handle.element = document.createElement('div');
    this.topLevelElement.appendChild(handle.element);

    // Build the class name for the handle
    var verticalClass = "";
    var horizontalClass = "";
    if (north) verticalClass = "n";
    if (south) verticalClass = "s";
    if (east) horizontalClass = "e";
    if (west) horizontalClass = "w";
    var cssClass = "resize-handle-" + verticalClass + horizontalClass;
    if (verticalClass.length > 0 && horizontalClass.length > 0)
        handle.corner = true;

    handle.element.classList.add(handle.corner ? "resize-handle-corner" : "resize-handle");
    handle.element.classList.add(cssClass);
    this.resizeHandles.push(handle);

    var self = this;
    handle.mouseDownHandler = new dockspawn.EventHandler(handle.element, 'mousedown', function(e) { self.onMouseDown(handle, e); });
};

dockspawn.ResizableContainer.prototype.saveState = function(state)
{
    this.delegate.saveState(state);
};

dockspawn.ResizableContainer.prototype.loadState = function(state)
{
    this.delegate.loadState(state);
};

Object.defineProperty(dockspawn.ResizableContainer.prototype, "width", {
    get: function() { return this.delegate.width; }
});

Object.defineProperty(dockspawn.ResizableContainer.prototype, "height", {
    get: function() { return this.delegate.height; }
});

dockspawn.ResizableContainer.prototype.name = function(value)
{
    if (value)
        this.delegate.name = value;
    return this.delegate.name;
};

dockspawn.ResizableContainer.prototype.resize = function(width, height)
{
    this.delegate.resize(width, height);
    this._adjustResizeHandles(width, height);
};

dockspawn.ResizableContainer.prototype._adjustResizeHandles = function(width, height)
{
    var self = this;
    this.resizeHandles.forEach(function(handle) {
        handle.adjustSize(self.topLevelElement, width, height);
    });
};

dockspawn.ResizableContainer.prototype.performLayout = function(children)
{
    this.delegate.performLayout(children);
};

dockspawn.ResizableContainer.prototype.destroy = function()
{
    this.removeDecorator();
    this.delegate.destroy();
};

dockspawn.ResizableContainer.prototype.removeDecorator = function()
{
};

dockspawn.ResizableContainer.prototype.onMouseMoved = function(handle, e)
{
    if (!this.readyToProcessNextResize)
        return;
    this.readyToProcessNextResize = false;

//    window.requestLayoutFrame(() {
    this.dockManager.suspendLayout();
    var currentMousePosition = new Point(e.pageX, e.pageY);
    var dx = Math.floor(currentMousePosition.x - this.previousMousePosition.x);
    var dy = Math.floor(currentMousePosition.y - this.previousMousePosition.y);
    this._performDrag(handle, dx, dy);
    this.previousMousePosition = currentMousePosition;
    this.readyToProcessNextResize = true;
    this.dockManager.resumeLayout();
//    });
};

dockspawn.ResizableContainer.prototype.onMouseDown = function(handle, event)
{
    this.previousMousePosition = new Point(event.pageX, event.pageY);
    if (handle.mouseMoveHandler)
    {
        handle.mouseMoveHandler.cancel();
        delete handle.mouseMoveHandler
    }
    if (handle.mouseUpHandler)
    {
        handle.mouseUpHandler.cancel();
        delete handle.mouseUpHandler
    }

    // Create the mouse event handlers
    var self = this;
    handle.mouseMoveHandler = new dockspawn.EventHandler(window, 'mousemove', function(e) { self.onMouseMoved(handle, e); });
    handle.mouseUpHandler = new dockspawn.EventHandler(window, 'mouseup', function(e) { self.onMouseUp(handle, e); });

    document.body.classList.add("disable-selection");
};

dockspawn.ResizableContainer.prototype.onMouseUp = function(handle, event)
{
    handle.mouseMoveHandler.cancel();
    handle.mouseUpHandler.cancel();
    delete handle.mouseMoveHandler;
    delete handle.mouseUpHandler;

    document.body.classList.remove("disable-selection");
};

dockspawn.ResizableContainer.prototype._performDrag = function(handle, dx, dy)
{
    var bounds = {};
    bounds.left = getPixels(this.topLevelElement.style.marginLeft);
    bounds.top = getPixels(this.topLevelElement.style.marginTop);
    bounds.width = this.topLevelElement.clientWidth;
    bounds.height = this.topLevelElement.clientHeight;

    if (handle.east) this._resizeEast(dx, bounds);
    if (handle.west) this._resizeWest(dx, bounds);
    if (handle.north) this._resizeNorth(dy, bounds);
    if (handle.south) this._resizeSouth(dy, bounds);
};

dockspawn.ResizableContainer.prototype._resizeWest = function(dx, bounds)
{
    this._resizeContainer(dx, 0, -dx, 0, bounds);
};

dockspawn.ResizableContainer.prototype._resizeEast = function(dx, bounds)
{
    this._resizeContainer(0, 0, dx, 0, bounds);
};

dockspawn.ResizableContainer.prototype._resizeNorth = function(dy, bounds)
{
    this._resizeContainer(0, dy, 0, -dy, bounds);
};

dockspawn.ResizableContainer.prototype._resizeSouth = function(dy, bounds)
{
    this._resizeContainer(0, 0, 0, dy, bounds);
};

dockspawn.ResizableContainer.prototype._resizeContainer = function(leftDelta, topDelta, widthDelta, heightDelta, bounds)
{
    bounds.left += leftDelta;
    bounds.top += topDelta;
    bounds.width += widthDelta;
    bounds.height += heightDelta;

    var minWidth = 50;  // TODO: Move to external configuration
    var minHeight = 50;  // TODO: Move to external configuration
    bounds.width = Math.max(bounds.width, minWidth);
    bounds.height = Math.max(bounds.height, minHeight);

    this.topLevelElement.style.marginLeft = bounds.left + "px";
    this.topLevelElement.style.marginTop = bounds.top + "px";

    this.resize(bounds.width, bounds.height);
};


function ResizeHandle()
{
    this.element = undefined;
    this.handleSize = 6;   // TODO: Get this from DOM
    this.cornerSize = 12;  // TODO: Get this from DOM
    this.east = false;
    this.west = false;
    this.north = false;
    this.south = false;
    this.corner = false;
}

ResizeHandle.prototype.adjustSize = function(container, clientWidth, clientHeight)
{
    if (this.corner)
    {
        if (this.west) this.element.style.left = "0px";
        if (this.east) this.element.style.left = (clientWidth - this.cornerSize) + "px";
        if (this.north) this.element.style.top = "0px";
        if (this.south) this.element.style.top = (clientHeight - this.cornerSize) + "px";
    }
    else
    {
        if (this.west)
        {
            this.element.style.left = "0px";
            this.element.style.top = this.cornerSize + "px";
        }
        if (this.east) {
            this.element.style.left = (clientWidth - this.handleSize) + "px";
            this.element.style.top = this.cornerSize + "px";
        }
        if (this.north) {
            this.element.style.left = this.cornerSize + "px";
            this.element.style.top = "0px";
        }
        if (this.south) {
            this.element.style.left = this.cornerSize + "px";
            this.element.style.top = (clientHeight - this.handleSize) + "px";
        }

        if (this.west || this.east) {
            this.element.style.height = (clientHeight - this.cornerSize * 2) + "px";
        } else {
            this.element.style.width = (clientWidth - this.cornerSize * 2) + "px";
        }
    }
};


dockspawn.Exception = function(message)
{
    this.message = message;
}

dockspawn.Exception.prototype.toString = function()
{
    return this.message;
};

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


dockspawn.DockLayoutEngine = function(dockManager)
{
    this.dockManager = dockManager;
}

/** docks the [newNode] to the left of [referenceNode] */
dockspawn.DockLayoutEngine.prototype.dockLeft = function(referenceNode, newNode)
{
    this._performDock(referenceNode, newNode, "horizontal", true);
};

/** docks the [newNode] to the right of [referenceNode] */
dockspawn.DockLayoutEngine.prototype.dockRight = function(referenceNode, newNode) {
    this._performDock(referenceNode, newNode, "horizontal", false);
};

/** docks the [newNode] to the top of [referenceNode] */
dockspawn.DockLayoutEngine.prototype.dockUp = function(referenceNode, newNode) {
    this._performDock(referenceNode, newNode, "vertical", true);
};

/** docks the [newNode] to the bottom of [referenceNode] */
dockspawn.DockLayoutEngine.prototype.dockDown = function(referenceNode, newNode) {
    this._performDock(referenceNode, newNode, "vertical", false);
};

/** docks the [newNode] by creating a new tab inside [referenceNode] */
dockspawn.DockLayoutEngine.prototype.dockFill = function(referenceNode, newNode) {
    this._performDock(referenceNode, newNode, "fill", false);
};

dockspawn.DockLayoutEngine.prototype.undock = function(node)
{
    var parentNode = node.parent;
    if (!parentNode)
        throw new dockspawn.Exception("Cannot undock.  panel is not a leaf node");

    // Get the position of the node relative to it's siblings
    var siblingIndex = parentNode.children.indexOf(node);

    // Detach the node from the dock manager's tree hierarchy
    node.detachFromParent();

    // Fix the node's parent hierarchy
    if (parentNode.children.length < parentNode.container.minimumAllowedChildNodes) {
        // If the child count falls below the minimum threshold, destroy the parent and merge
        // the children with their grandparents
        var grandParent = parentNode.parent;
        for (var i = 0; i < parentNode.children.length; i++)
        {
            var otherChild = parentNode.children[i];
            if (grandParent)
            {
                // parent node is not a root node
                grandParent.addChildAfter(parentNode, otherChild);
                parentNode.detachFromParent();
                parentNode.container.destroy();
                grandParent.performLayout();
            }
            else
            {
                // Parent is a root node.
                // Make the other child the root node
                parentNode.detachFromParent();
                parentNode.container.destroy();
                this.dockManager.setRootNode(otherChild);
            }
        }
    }
    else
    {
        // the node to be removed has 2 or more other siblings. So it is safe to continue
        // using the parent composite container.
        parentNode.performLayout();

        // Set the next sibling as the active child (e.g. for a Tab host, it would select it as the active tab)
        if (parentNode.children.length > 0)
        {
            var nextActiveSibling = parentNode.children[Math.max(0, siblingIndex - 1)];
            parentNode.container.setActiveChild(nextActiveSibling.container);
        }
    }
    this.dockManager.invalidate();
	this.dockManager.notifyOnUnDock(node);
};

dockspawn.DockLayoutEngine.prototype._performDock = function(referenceNode, newNode, direction, insertBeforeReference)
{
    if (referenceNode.parent && referenceNode.parent.container.containerType == "fill")
        referenceNode = referenceNode.parent;

    if (direction == "fill" && referenceNode.container.containerType == "fill")
    {
        referenceNode.addChild(newNode);
        referenceNode.performLayout();
        referenceNode.container.setActiveChild(newNode.container);
        return;
    }

    // Check if reference node is root node
    var model = this.dockManager.context.model;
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

        // Attach the root node to the dock manager's DOM
		this.dockManager.setRootNode(compositeNode);
        this.dockManager.rebuildLayout(this.dockManager.context.model.rootNode);
        compositeNode.container.setActiveChild(newNode.container);
        return;
    }

    if (referenceNode.parent.container.containerType != direction) {
        var referenceParent = referenceNode.parent;

        // Get the dimensions of the reference node, for resizing later on
        var referenceNodeWidth = referenceNode.container.containerElement.clientWidth;
        var referenceNodeHeight = referenceNode.container.containerElement.clientHeight;

        // Get the dimensions of the reference node, for resizing later on
        var referenceNodeParentWidth = referenceParent.container.containerElement.clientWidth;
        var referenceNodeParentHeight = referenceParent.container.containerElement.clientHeight;

        // Replace the reference node with a new composite node with the reference and new node as it's children
        var compositeContainer = this._createDockContainer(direction, newNode, referenceNode);
        var compositeNode = new dockspawn.DockNode(compositeContainer);

        referenceParent.addChildAfter(referenceNode, compositeNode);
        referenceNode.detachFromParent();
        removeNode(referenceNode.container.containerElement);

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

        referenceParent.performLayout();
        compositeNode.performLayout();

        compositeNode.container.setActiveChild(newNode.container);
        compositeNode.container.resize(referenceNodeWidth, referenceNodeHeight);
        referenceParent.container.resize(referenceNodeParentWidth, referenceNodeParentHeight);
    }
    else
    {
        // Add as a sibling, since the parent of the reference node is of the right composite type
        var referenceParent = referenceNode.parent;
        if (insertBeforeReference)
            referenceParent.addChildBefore(referenceNode, newNode);
        else
            referenceParent.addChildAfter(referenceNode, newNode);
        referenceParent.performLayout();
        referenceParent.container.setActiveChild(newNode.container);
    }

    // force resize the panel
    var containerWidth = newNode.container.containerElement.clientWidth;
    var containerHeight = newNode.container.containerElement.clientHeight;
    newNode.container.resize(containerWidth, containerHeight);
	
	this.dockManager.notifyOnDock(newNode);
};

dockspawn.DockLayoutEngine.prototype._forceResizeCompositeContainer = function(container)
{
    var width = container.containerElement.clientWidth;
    var height = container.containerElement.clientHeight;
    container.resize(width, height);
};

dockspawn.DockLayoutEngine.prototype._createDockContainer = function(containerType, newNode, referenceNode)
{
    if (containerType == "horizontal")
        return new dockspawn.HorizontalDockContainer(this.dockManager, [newNode.container, referenceNode.container]);
    if (containerType == "vertical")
        return new dockspawn.VerticalDockContainer(this.dockManager, [newNode.container, referenceNode.container]);
    if (containerType == "fill")
        return new dockspawn.FillDockContainer(this.dockManager);
    throw new dockspawn.Exception("Failed to create dock container of type: " + containerType);
};


/**
 * Gets the bounds of the new node if it were to dock with the specified configuration
 * The state is not modified in this function.  It is used for showing a preview of where
 * the panel would be docked when hovered over a dock wheel button.
 *
 * It delegates to the constraint engine, which solves a DOM-free copy of the
 * tree, preserving the original no-side-effect contract. An infeasible
 * candidate returns null.
 */
dockspawn.DockLayoutEngine.prototype.getDockBounds = function(referenceNode, containerToDock, direction, insertBeforeReference)
{
    return this.dockManager.previewDock(referenceNode, containerToDock, direction, insertBeforeReference);
};

dockspawn.DockLayoutEngine.prototype._getVaringDimension = function(container, direction)
{
    if (direction == "vertical")
        return container.height;
    if (direction == "horizontal")
        return container.width;
    return 0;
};


dockspawn.DockManagerContext = function(dockManager)
{
    this.dockManager = dockManager;
    this.model = new dockspawn.DockModel();
    this.documentManagerView = new dockspawn.DocumentManagerContainer(this.dockManager);
};

/**
 * The Dock Model contains the tree hierarchy that represents the state of the
 * panel placement within the dock manager.
 */
dockspawn.DockModel = function()
{
    this.rootNode = this.documentManagerNode = undefined;
};

dockspawn.DockNode = function(container)
{
    /** The dock container represented by this node */
    this.container = container;
    this.children = [];
    /**
     * Preferred split-axis weights for the children of a horizontal/vertical
     * node. They are never overwritten by clamping or resizing; null means the
     * weights have to be derived from the current child sizes on first use.
     * weightsInitialized flips true once a layout has committed real
     * proportions (or weights were set explicitly / restored from state).
     */
    this.weights = null;
    this.weightsInitialized = false;
}

dockspawn.DockNode.prototype.detachFromParent = function()
{
    if (this.parent)
    {
        this.parent.removeChild(this);
        delete this.parent;
    }
};

dockspawn.DockNode.prototype.removeChild = function(childNode)
{
    var index = this.children.indexOf(childNode);
    if (index >= 0)
        this.children.splice(index, 1);
};

dockspawn.DockNode.prototype.addChild = function(childNode)
{
    childNode.detachFromParent();
    childNode.parent = this;
    this.children.push(childNode);
};

dockspawn.DockNode.prototype.addChildBefore = function(referenceNode, childNode)
{
    this._addChildWithDirection(referenceNode, childNode, true);
};

dockspawn.DockNode.prototype.addChildAfter = function(referenceNode, childNode)
{
    this._addChildWithDirection(referenceNode, childNode, false);
};

dockspawn.DockNode.prototype._addChildWithDirection = function(referenceNode, childNode, before)
{
    // Detach this node from it's parent first
    childNode.detachFromParent();
    childNode.parent = this;

    var referenceIndex = this.children.indexOf(referenceNode);
    var preList = this.children.slice(0, referenceIndex);
    var postList = this.children.slice(referenceIndex + 1, this.children.length);

    this.children = preList.slice(0);
    if (before)
    {
        this.children.push(childNode);
        this.children.push(referenceNode);
    }
    else
    {
        this.children.push(referenceNode);
        this.children.push(childNode);
    }
    Array.prototype.push.apply(this.children, postList);
};

dockspawn.DockNode.prototype.performLayout = function()
{
    var childContainers = this.children.map(function(childNode) { return childNode.container; });
    this.container.performLayout(childContainers);
};

dockspawn.DockNode.prototype.debug_DumpTree = function(indent)
{
    if (indent === undefined)
        indent = 0;

    var message = this.container.name;
    for (var i = 0; i < indent; i++)
        message = "\t" + message;

    var parentType = this.parent === undefined ? "null" : this.parent.container.containerType;
    console.log(">>" + message + " [" + parentType + "]");

    this.children.forEach(function(childNode) { childNode.debug_DumpTree(indent + 1) });
};

/**
 * Manages the dock overlay buttons that are displayed over the dock manager
 */
dockspawn.DockWheel = function(dockManager)
{
    this.dockManager = dockManager;
    this.elementMainWheel = document.createElement("div");    // Contains the main wheel's 5 dock buttons
    this.elementSideWheel = document.createElement("div");    // Contains the 4 buttons on the side
    this.wheelItems = {};
    var wheelTypes = [
        "left", "right", "top", "down", "fill",     // Main dock wheel buttons
        "left-s", "right-s", "top-s", "down-s"      // Buttons on the extreme 4 sides
    ];
    var self = this;
    wheelTypes.forEach(function(wheelType)
    {
        self.wheelItems[wheelType] = new DockWheelItem(self, wheelType);
        if (wheelType.substr(-2, 2) == "-s")
            // Side button
            self.elementSideWheel.appendChild(self.wheelItems[wheelType].element);
        else
            // Main dock wheel button
            self.elementMainWheel.appendChild(self.wheelItems[wheelType].element);
    });

    var zIndex = 100000;
    this.elementMainWheel.classList.add("dock-wheel-base");
    this.elementSideWheel.classList.add("dock-wheel-base");
    this.elementMainWheel.style.zIndex = zIndex + 1;
    this.elementSideWheel.style.zIndex = zIndex;
    this.elementPanelPreview = document.createElement("div");  // Used for showing the preview of where the panel would be docked
    this.elementPanelPreview.classList.add("dock-wheel-panel-preview");
    this.elementPanelPreview.style.zIndex = zIndex - 1;
    this.activeDialog = undefined;  // The dialog being dragged, when the wheel is visible
    this._activeNode = undefined;
    this._visible = false;
};

/** The node over which the dock wheel is being displayed on */
Object.defineProperty(dockspawn.DockWheel.prototype, "activeNode", {
    get: function() { return this._activeNode; },
    set: function(value)
    {
        var previousValue = this._activeNode;
        this._activeNode = value;

        if (previousValue !== this._activeNode)
        {
            // The active node has been changed.
            // Reattach the wheel to the new node's element and show it again
            if (this._visible)
                this.showWheel();
        }
    }
});

dockspawn.DockWheel.prototype.showWheel = function()
{
    this._visible = true;
    if (!this.activeNode)
    {
        // No active node selected. make sure the wheel is invisible
        removeNode(this.elementMainWheel);
        removeNode(this.elementSideWheel);
        return;
    }
    var element = this.activeNode.container.containerElement;
    var containerWidth = element.clientWidth;
    var containerHeight = element.clientHeight;
    var baseX = Math.floor(containerWidth / 2) + element.offsetLeft;
    var baseY = Math.floor(containerHeight / 2) + element.offsetTop;
    this.elementMainWheel.style.left = baseX + "px";
    this.elementMainWheel.style.top = baseY + "px";

    // The positioning of the main dock wheel buttons is done automatically through CSS
    // Dynamically calculate the positions of the buttons on the extreme sides of the dock manager
    var sideMargin = 20;
    var dockManagerWidth = this.dockManager.element.clientWidth;
    var dockManagerHeight = this.dockManager.element.clientHeight;
    var dockManagerOffsetX = this.dockManager.element.offsetLeft;
    var dockManagerOffsetY = this.dockManager.element.offsetTop;

    removeNode(this.elementMainWheel);
    removeNode(this.elementSideWheel);
    element.appendChild(this.elementMainWheel);
    this.dockManager.element.appendChild(this.elementSideWheel);

    this._setWheelButtonPosition("left-s",   sideMargin, -dockManagerHeight / 2);
    this._setWheelButtonPosition("right-s",  dockManagerWidth - sideMargin * 2, -dockManagerHeight / 2);
    this._setWheelButtonPosition("top-s",    dockManagerWidth / 2, -dockManagerHeight + sideMargin);
    this._setWheelButtonPosition("down-s",   dockManagerWidth / 2, -sideMargin);
};

dockspawn.DockWheel.prototype._setWheelButtonPosition = function(wheelId, left, top)
{
    var item = this.wheelItems[wheelId];
    var itemHalfWidth = item.element.clientWidth / 2;
    var itemHalfHeight = item.element.clientHeight / 2;

    var x = Math.floor(left - itemHalfWidth);
    var y = Math.floor(top - itemHalfHeight);
//    item.element.style.left = "${x}px";
//    item.element.style.top = "${y}px";
    item.element.style.marginLeft = x + "px";
    item.element.style.marginTop = y + "px";
};

dockspawn.DockWheel.prototype.hideWheel = function()
{
    this._visible = false;
    this.activeNode = undefined;
    removeNode(this.elementMainWheel);
    removeNode(this.elementSideWheel);
    removeNode(this.elementPanelPreview);

    // deactivate all wheels
    for (var wheelType in this.wheelItems)
        this.wheelItems[wheelType].active = false;
};

dockspawn.DockWheel.prototype.onMouseOver = function(wheelItem, e)
{
    if (!this.activeDialog)
        return false;

    // Solve the tree that would result from this candidate. The real tree is
    // never detached: the manager builds a DOM-free hypothetical tree.
    var rootNode = this.dockManager.context.model.rootNode;
    var bounds;
    if (wheelItem.id == "top") {
        bounds = this.dockManager.previewDock(this.activeNode, this.activeDialog.panel, "vertical", true);
    } else if (wheelItem.id == "down") {
        bounds = this.dockManager.previewDock(this.activeNode, this.activeDialog.panel, "vertical", false);
    } else if (wheelItem.id == "left") {
        bounds = this.dockManager.previewDock(this.activeNode, this.activeDialog.panel, "horizontal", true);
    } else if (wheelItem.id == "right") {
        bounds = this.dockManager.previewDock(this.activeNode, this.activeDialog.panel, "horizontal", false);
    } else if (wheelItem.id == "fill") {
        bounds = this.dockManager.previewDock(this.activeNode, this.activeDialog.panel, "fill", false);
    } else if (wheelItem.id == "top-s") {
        bounds = this.dockManager.previewDock(rootNode, this.activeDialog.panel, "vertical", true);
    } else if (wheelItem.id == "down-s") {
        bounds = this.dockManager.previewDock(rootNode, this.activeDialog.panel, "vertical", false);
    } else if (wheelItem.id == "left-s") {
        bounds = this.dockManager.previewDock(rootNode, this.activeDialog.panel, "horizontal", true);
    } else if (wheelItem.id == "right-s") {
        bounds = this.dockManager.previewDock(rootNode, this.activeDialog.panel, "horizontal", false);
    }

    if (!bounds)
    {
        // Infeasible candidate: no highlight, no preview rectangle.
        removeNode(this.elementPanelPreview);
        return false;
    }

    this.dockManager.element.appendChild(this.elementPanelPreview);
    this.elementPanelPreview.style.left = Math.round(bounds.x) + "px";
    this.elementPanelPreview.style.top = Math.round(bounds.y) + "px";
    this.elementPanelPreview.style.width = Math.round(bounds.width) + "px";
    this.elementPanelPreview.style.height = Math.round(bounds.height) + "px";
    return true;
};

dockspawn.DockWheel.prototype.onMouseOut = function(wheelItem, e)
{
    removeNode(this.elementPanelPreview);
};

/**
 * Called if the dialog is dropped in a dock panel.
 * The dialog might not necessarily be dropped in one of the dock wheel buttons,
 * in which case the request will be ignored
 */
dockspawn.DockWheel.prototype.onDialogDropped = function(dialog)
{
    // Check if the dialog was dropped in one of the wheel items
    var wheelItem = this._getActiveWheelItem();
    if (wheelItem)
        return this._handleDockRequest(wheelItem, dialog);
    return false;
};

/**
 * Returns the wheel item which has the mouse cursor on top of it
 */
dockspawn.DockWheel.prototype._getActiveWheelItem = function()
{
    for (var wheelType in this.wheelItems)
    {
        var wheelItem = this.wheelItems[wheelType];
        if (wheelItem.active)
            return wheelItem;
    }
    return undefined;
};

dockspawn.DockWheel.prototype._handleDockRequest = function(wheelItem, dialog)
{
    if (!this.activeNode)
        return false;
    if (wheelItem.id == "left") {
        return this.dockManager.dockDialogLeft(this.activeNode, dialog);
    } else if (wheelItem.id == "right") {
        return this.dockManager.dockDialogRight(this.activeNode, dialog);
    } else if (wheelItem.id == "top") {
        return this.dockManager.dockDialogUp(this.activeNode, dialog);
    } else if (wheelItem.id == "down") {
        return this.dockManager.dockDialogDown(this.activeNode, dialog);
    } else if (wheelItem.id == "fill") {
        return this.dockManager.dockDialogFill(this.activeNode, dialog);
    } else if (wheelItem.id == "left-s") {
        return this.dockManager.dockDialogLeft(this.dockManager.context.model.rootNode, dialog);
    } else if (wheelItem.id == "right-s") {
        return this.dockManager.dockDialogRight(this.dockManager.context.model.rootNode, dialog);
    } else if (wheelItem.id == "top-s") {
        return this.dockManager.dockDialogUp(this.dockManager.context.model.rootNode, dialog);
    } else if (wheelItem.id == "down-s") {
        return this.dockManager.dockDialogDown(this.dockManager.context.model.rootNode, dialog);
    }
    return false;
};

function DockWheelItem(wheel, id)
{
    this.wheel = wheel;
    this.id = id;
    var wheelType = id.replace("-s", "");
    this.element = document.createElement("div");
    this.element.classList.add("dock-wheel-item");
    this.element.classList.add("disable-selection");
    this.element.classList.add("dock-wheel-" + wheelType);
    this.element.classList.add("dock-wheel-" + wheelType + "-icon");
    this.hoverIconClass = "dock-wheel-" + wheelType + "-icon-hover";
    this.mouseOverHandler = new dockspawn.EventHandler(this.element, 'mouseover', this.onMouseMoved.bind(this));
    this.mouseOutHandler = new dockspawn.EventHandler(this.element, 'mouseout', this.onMouseOut.bind(this));
    this.active = false;    // Becomes active when the mouse is hovered over it
};

DockWheelItem.prototype.onMouseMoved = function(e)
{
    // Only highlight a candidate when its resulting tree is actually feasible.
    var feasible = this.wheel.onMouseOver(this, e);
    if (feasible)
    {
        this.active = true;
        this.element.classList.add(this.hoverIconClass);
    }
};

DockWheelItem.prototype.onMouseOut = function(e)
{
    this.active = false;
    this.element.classList.remove(this.hoverIconClass);
    this.wheel.onMouseOut(this, e);
};




dockspawn.FillDockContainer = function(dockManager, tabStripDirection)
{
    if (arguments.length == 0)
        return;

    if (tabStripDirection === undefined)
        tabStripDirection = dockspawn.TabHost.DIRECTION_BOTTOM;

    this.dockManager = dockManager;
    this.tabOrientation = tabStripDirection;
    this.name = getNextId("fill_");
    this.element = document.createElement("div");
    this.containerElement = this.element;
    this.containerType = "fill";
    this.minimumAllowedChildNodes = 2;
    this.element.classList.add("dock-container");
    this.element.classList.add("dock-container-fill");
    this.tabHost = new dockspawn.TabHost(this.tabOrientation);
    this.element.appendChild(this.tabHost.hostElement);
}

dockspawn.FillDockContainer.prototype.setActiveChild = function(child)
{
    this.tabHost.setActiveTab(child);
};

dockspawn.FillDockContainer.prototype.resize = function(width, height)
{
    this.element.style.width = width + "px";
    this.element.style.height = height + "px";
    this.tabHost.resize(width, height);
};

dockspawn.FillDockContainer.prototype.performLayout = function(children)
{
    this.tabHost.performLayout(children);
};

dockspawn.FillDockContainer.prototype.destroy = function()
{
    if (removeNode(this.element))
        delete this.element;
};

dockspawn.FillDockContainer.prototype.saveState = function(state)
{
    state.width = this.width;
    state.height = this.height;
};

dockspawn.FillDockContainer.prototype.loadState = function(state)
{
    this.width = state.width;
    this.height = state.height;
};

Object.defineProperty(dockspawn.FillDockContainer.prototype, "width", {
    get: function() { return this.element.clientWidth; },
    set: function(value) { this.element.style.width = value + "px" }
});

Object.defineProperty(dockspawn.FillDockContainer.prototype, "height", {
    get: function() { return this.element.clientHeight; },
    set: function(value) { this.element.style.height = value + "px" }
});


/**
 * The document manager is then central area of the dock layout hierarchy.
 * This is where more important panels are placed (e.g. the text editor in an IDE,
 * 3D view in a modelling package etc
 */
dockspawn.DocumentManagerContainer = function(dockManager)
{
    dockspawn.FillDockContainer.call(this, dockManager, dockspawn.TabHost.DIRECTION_TOP);
    this.minimumAllowedChildNodes = 0;
    this.element.classList.add("document-manager");
    this.tabHost.createTabPage = this._createDocumentTabPage;
    this.tabHost.displayCloseButton = true;
};
dockspawn.DocumentManagerContainer.prototype = new dockspawn.FillDockContainer();
dockspawn.DocumentManagerContainer.prototype.constructor = dockspawn.DocumentManagerContainer;

dockspawn.DocumentManagerContainer.prototype._createDocumentTabPage = function(tabHost, container)
{
    return new dockspawn.DocumentTabPage(tabHost, container);
};

dockspawn.DocumentManagerContainer.prototype.saveState = function(state)
{
    dockspawn.FillDockContainer.prototype.saveState.call(this, state);
    state.documentManager = true;
};

/** Returns the selected document tab */
dockspawn.DocumentManagerContainer.prototype.selectedTab = function()
{
    return this.tabHost.activeTab;
};

/**
 * Specialized tab page that doesn't display the panel's frame when docked in a tab page
 */
dockspawn.DocumentTabPage = function(host, container)
{
    dockspawn.TabPage.call(this, host, container);

    // If the container is a panel, extract the content element and set it as the tab's content
    if (this.container.containerType == "panel")
    {
        this.panel = container;
        this.containerElement = this.panel.elementContent;

        // detach the container element from the panel's frame.
        // It will be reattached when this tab page is destroyed
        // This enables the panel's frame (title bar etc) to be hidden
        // inside the tab page
        removeNode(this.containerElement);
    }
};
dockspawn.DocumentTabPage.prototype = new dockspawn.TabPage();
dockspawn.DocumentTabPage.prototype.constructor = dockspawn.DocumentTabPage;

dockspawn.DocumentTabPage.prototype.destroy = function()
{
    dockspawn.TabPage.prototype.destroy.call(this);

    // Restore the panel content element back into the panel frame
    removeNode(this.containerElement);
    this.panel.elementContentHost.appendChild(this.containerElement);
};


/**
 * A splitter panel manages the child containers inside it with splitter bars.
 * It can be stacked horizontally or vertically
 */
dockspawn.SplitterPanel = function(childContainers, stackedVertical)
{
    this.childContainers = childContainers;
    this.stackedVertical = stackedVertical;
    this.panelElement = document.createElement('div');
    this.spiltterBars = [];
    this._buildSplitterDOM();
};

dockspawn.SplitterPanel.prototype._buildSplitterDOM = function()
{
    if (this.childContainers.length <= 1)
        throw new dockspawn.Exception("Splitter panel should contain atleast 2 panels");

    this.spiltterBars = [];
    for (var i = 0; i < this.childContainers.length - 1; i++)
    {
        var previousContainer = this.childContainers[i];
        var nextContainer = this.childContainers[i + 1];
        var splitterBar = new dockspawn.SplitterBar(previousContainer, nextContainer, this.stackedVertical);
        this.spiltterBars.push(splitterBar);

        // Add the container and split bar to the panel's base div element
        this._insertContainerIntoPanel(previousContainer);
        this.panelElement.appendChild(splitterBar.barElement);
    }
    this._insertContainerIntoPanel(this.childContainers.slice(-1)[0]);
};

dockspawn.SplitterPanel.prototype.performLayout = function(children)
{
    this.removeFromDOM();

    // rebuild
    this.childContainers = children;
    this._buildSplitterDOM();
};

dockspawn.SplitterPanel.prototype.removeFromDOM = function()
{
    this.childContainers.forEach(function(container)
    {
        if (container.containerElement)
        {
            container.containerElement.classList.remove("splitter-container-vertical");
            container.containerElement.classList.remove("splitter-container-horizontal");
            removeNode(container.containerElement);
        }
    });
    this.spiltterBars.forEach(function(bar) { removeNode(bar.barElement); });
};

dockspawn.SplitterPanel.prototype.destroy = function()
{
    this.removeFromDOM();
    this.panelElement.parentNode.removeChild(this.panelElement);
};

dockspawn.SplitterPanel.prototype._insertContainerIntoPanel = function(container)
{
    if (!container)
    {
        console.log('undefined');
    }

    removeNode(container.containerElement);
    this.panelElement.appendChild(container.containerElement);
    container.containerElement.classList.add(this.stackedVertical ? "splitter-container-vertical" : "splitter-container-horizontal");
};

/**
 * Sets the percentage of space the specified [container] takes in the split panel
 * The percentage is specified in [ratio] and is between 0..1
 */
dockspawn.SplitterPanel.prototype.setContainerRatio = function(container, ratio)
{
    var splitPanelSize = this.stackedVertical ? this.panelElement.clientHeight : this.panelElement.clientWidth;
    var newContainerSize = splitPanelSize * ratio;
    var barSize = this.stackedVertical ? this.spiltterBars[0].barElement.clientHeight : this.spiltterBars[0].barElement.clientWidth;

    var otherPanelSizeQuota = splitPanelSize - newContainerSize - barSize * this.spiltterBars.length;
    var otherPanelScaleMultipler = otherPanelSizeQuota / splitPanelSize;

    for (var i = 0; i < this.childContainers.length; i++)
    {
        var child = this.childContainers[i];
        var size;
        if (child !== container)
        {
            size = this.stackedVertical ? child.containerElement.clientHeight : child.containerElement.clientWidth;
            size *= otherPanelScaleMultipler;
        }
        else
            size = newContainerSize;

        if (this.stackedVertical)
            child.resize(child.width, Math.floor(size));
        else
            child.resize(Math.floor(size), child.height);
    }
};

dockspawn.SplitterPanel.prototype.resize = function(width, height)
{
    if (this.childContainers.length <= 1)
        return;

    // The dock manager's constraint engine owns the child sizes: it walks the
    // tree and resizes every child with its solved rectangle. Here we only
    // size the panel element and the splitter bars' cross dimension.
    var manager = this.childContainers[0] && this.childContainers[0].dockManager;
    if (manager && manager._constraintEngine)
    {
        for (var b = 0; b < this.spiltterBars.length; b++)
        {
            var managedBar = this.spiltterBars[b];
            if (this.stackedVertical)
                managedBar.barElement.style.width = width + "px";
            else
                managedBar.barElement.style.height = height + "px";
        }
        this.panelElement.style.width = width + "px";
        this.panelElement.style.height = height + "px";
        return;
    }

    // Adjust the fixed dimension that is common to all (i.e. width, if stacked vertical; height, if stacked horizontally)
    for (var i = 0; i < this.childContainers.length; i++)
    {
        var childContainer = this.childContainers[i];
        if (this.stackedVertical)
            childContainer.resize(width, childContainer.height);
        else
            childContainer.resize(childContainer.width, height);

        if (i < this.spiltterBars.length) {
            var splitBar = this.spiltterBars[i];
            if (this.stackedVertical)
                splitBar.barElement.style.width = width + "px";
            else
                splitBar.barElement.style.height = height + "px";
        }
    }

    // Adjust the varying dimension
    var totalChildPanelSize = 0;
    // Find out how much space existing child containers take up (excluding the splitter bars)
    var self = this;
    this.childContainers.forEach(function(container)
    {
        var size = self.stackedVertical ?
            container.height :
            container.width;
        totalChildPanelSize += size;
    });

    // Get the thickness of the bar
    var barSize = this.stackedVertical ? this.spiltterBars[0].barElement.clientHeight : this.spiltterBars[0].barElement.clientWidth;

    // Find out how much space existing child containers will take after being resized (excluding the splitter bars)
    var targetTotalChildPanelSize = this.stackedVertical ? height : width;
    targetTotalChildPanelSize -= barSize * this.spiltterBars.length;

    // Get the scale multiplier
    totalChildPanelSize = Math.max(totalChildPanelSize, 1);
    var scaleMultiplier = targetTotalChildPanelSize / totalChildPanelSize;

    // Update the size with this multiplier
    var updatedTotalChildPanelSize = 0;
    for (var i = 0; i < this.childContainers.length; i++)
    {
        var child = this.childContainers[i];
        var original = this.stackedVertical ?
            child.containerElement.clientHeight :
            child.containerElement.clientWidth;

        var newSize = Math.floor(original * scaleMultiplier);
        updatedTotalChildPanelSize += newSize;

        // If this is the last node, add any extra pixels to fix the rounding off errors and match the requested size
        if (i == this.childContainers.length - 1)
            newSize += targetTotalChildPanelSize - updatedTotalChildPanelSize;

        // Set the size of the panel
        if (this.stackedVertical)
            child.resize(child.width, newSize);
        else
            child.resize(newSize, child.height);
    }

    this.panelElement.style.width = width + "px";
    this.panelElement.style.height = height + "px";
};


dockspawn.SplitterDockContainer = function(name, dockManager, childContainers)
{
    // for prototype inheritance purposes only
    if (arguments.length == 0)
        return;

    this.name = name;
    this.dockManager = dockManager;
    this.splitterPanel = new dockspawn.SplitterPanel(childContainers, this.stackedVertical);
    this.containerElement = this.splitterPanel.panelElement;
    this.minimumAllowedChildNodes = 2;
}

dockspawn.SplitterDockContainer.prototype.resize = function(width, height)
{
//    if (_cachedWidth == _cachedWidth && _cachedHeight == _height) {
//      // No need to resize
//      return;
//    }
    this.splitterPanel.resize(width, height);
    this._cachedWidth = width;
    this._cachedHeight = height;
};

dockspawn.SplitterDockContainer.prototype.performLayout = function(childContainers)
{
    this.splitterPanel.performLayout(childContainers);
};

dockspawn.SplitterDockContainer.prototype.setActiveChild = function(child)
{
};

dockspawn.SplitterDockContainer.prototype.destroy = function()
{
    this.splitterPanel.destroy();
};

/**
 * Sets the percentage of space the specified [container] takes in the split panel
 * The percentage is specified in [ratio] and is between 0..1
 */
dockspawn.SplitterDockContainer.prototype.setContainerRatio = function(container, ratio)
{
    this.splitterPanel.setContainerRatio(container, ratio);
    this.resize(this.width, this.height);
};

dockspawn.SplitterDockContainer.prototype.saveState = function(state)
{
    state.width = this.width;
    state.height = this.height;
};

dockspawn.SplitterDockContainer.prototype.loadState = function(state)
{
    this.resize(state.width, state.height);
};

Object.defineProperty(dockspawn.SplitterDockContainer.prototype, "width", {
    get: function()
    {
        if (this._cachedWidth === undefined)
            this._cachedWidth = this.splitterPanel.panelElement.clientWidth;
        return this._cachedWidth;
    }
});

Object.defineProperty(dockspawn.SplitterDockContainer.prototype, "height", {
    get: function()
    {
        if (this._cachedHeight === undefined)
            this._cachedHeight = this.splitterPanel.panelElement.clientHeight;
        return this._cachedHeight;
    }
});


dockspawn.HorizontalDockContainer = function(dockManager, childContainers)
{
    this.stackedVertical = false;
    dockspawn.SplitterDockContainer.call(this, getNextId("horizontal_splitter_"), dockManager, childContainers);
    this.containerType = "horizontal";
};
dockspawn.HorizontalDockContainer.prototype = new dockspawn.SplitterDockContainer();
dockspawn.HorizontalDockContainer.prototype.constructor = dockspawn.HorizontalDockContainer;

/**
 * This dock container wraps the specified element on a panel frame with a title bar and close button
 */
dockspawn.PanelContainer = function(elementContent, dockManager, title)
{
    if (!title)
        title = "Panel";
    this.elementContent = elementContent;
    this.dockManager = dockManager;
    this.title = title;
    this.containerType = "panel";
    this.iconName = "icon-circle-arrow-right";
    this.minimumAllowedChildNodes = 0;
    this._floatingDialog = undefined;
    if (dockManager && typeof dockManager._registerPanel === 'function')
        dockManager._registerPanel(this);
    this._initialize();
};

Object.defineProperty(dockspawn.PanelContainer.prototype, "floatingDialog", {
    get: function() { return this._floatingDialog; },
    set: function(value)
    {
        this._floatingDialog = value;
        var canUndock = (this._floatingDialog === undefined);
        this.undockInitiator.enabled = canUndock;
    }
});

dockspawn.PanelContainer.loadFromState = function(state, dockManager)
{
    var elementName = state.element;
    var elementContent = document.getElementById(elementName);
    var ret = new dockspawn.PanelContainer(elementContent, dockManager);
    ret.elementContent = elementContent;
    ret._initialize();
    ret.loadState(state);
    return ret;
};

dockspawn.PanelContainer.prototype.saveState = function(state)
{
    state.element = this.elementContent.id;
    state.width = this.width;
    state.height = this.height;
};

dockspawn.PanelContainer.prototype.loadState = function(state)
{
    this.width = state.width;
    this.height = state.height;
    this.resize(this.width, this.height);
};

dockspawn.PanelContainer.prototype.setActiveChild = function(child)
{
};

Object.defineProperty(dockspawn.PanelContainer.prototype, "containerElement", {
    get: function() { return this.elementPanel; }
});

dockspawn.PanelContainer.prototype._initialize = function()
{
    this.name = getNextId("panel_");
    this.elementPanel = document.createElement('div');
    this.elementTitle = document.createElement('div');
    this.elementTitleText = document.createElement('div');
    this.elementContentHost = document.createElement('div');
    this.elementButtonClose = document.createElement('div');

    this.elementPanel.appendChild(this.elementTitle);
    this.elementTitle.appendChild(this.elementTitleText);
    this.elementTitle.appendChild(this.elementButtonClose);
    this.elementButtonClose.innerHTML = '<i class="icon-remove"></i>';
    this.elementButtonClose.classList.add("panel-titlebar-button-close");
    this.elementPanel.appendChild(this.elementContentHost);

    this.elementPanel.classList.add("panel-base");
    this.elementTitle.classList.add("panel-titlebar");
    this.elementTitle.classList.add("disable-selection");
    this.elementTitleText.classList.add("panel-titlebar-text");
    this.elementContentHost.classList.add("panel-content");

    // set the size of the dialog elements based on the panel's size
    var panelWidth = this.elementContent.clientWidth;
    var panelHeight = this.elementContent.clientHeight;
    var titleHeight = this.elementTitle.clientHeight;
    this._setPanelDimensions(panelWidth, panelHeight + titleHeight);

    // Add the panel to the body
    document.body.appendChild(this.elementPanel);

    this.closeButtonClickedHandler = new dockspawn.EventHandler(this.elementButtonClose, 'click', this.onCloseButtonClicked.bind(this));

    removeNode(this.elementContent);
    this.elementContentHost.appendChild(this.elementContent);

    // Extract the title from the content element's attribute
    var contentTitle = this.elementContent.getAttribute('caption');
    var contentIcon = this.elementContent.getAttribute('icon');
    if (contentTitle != null) this.title = contentTitle;
    if (contentIcon != null) this.iconName = contentIcon;
    this._updateTitle();

    this.undockInitiator = new dockspawn.UndockInitiator(this.elementTitle, this.performUndockToDialog.bind(this));
    delete this.floatingDialog;
};

dockspawn.PanelContainer.prototype.destroy = function()
{
    removeNode(this.elementPanel);
    if (this.closeButtonClickedHandler)
    {
        this.closeButtonClickedHandler.cancel();
        delete this.closeButtonClickedHandler;
    }
};

/**
 * Undocks the panel and and converts it to a dialog box
 */
dockspawn.PanelContainer.prototype.performUndockToDialog = function(e, dragOffset)
{
    this.undockInitiator.enabled = false;
    return this.dockManager.requestUndockToDialog(this, e, dragOffset);
};

/**
 * Undocks the container and from the layout hierarchy
 * The container would be removed from the DOM
 */
dockspawn.PanelContainer.prototype.performUndock = function()
{
    this.undockInitiator.enabled = false;
    this.dockManager.requestUndock(this);
};

dockspawn.PanelContainer.prototype.prepareForDocking = function()
{
    this.undockInitiator.enabled = true;
};

Object.defineProperty(dockspawn.PanelContainer.prototype, "width", {
    get: function() { return this._cachedWidth; },
    set: function(value)
    {
        if (value !== this._cachedWidth)
        {
            this._cachedWidth = value;
            this.elementPanel.style.width = value + "px";
        }
    }
});

Object.defineProperty(dockspawn.PanelContainer.prototype, "height", {
    get: function() { return this._cachedHeight; },
    set: function(value)
    {
        if (value !== this._cachedHeight)
        {
            this._cachedHeight = value;
            this.elementPanel.style.height = value + "px";
        }
    }
});

dockspawn.PanelContainer.prototype.resize = function(width,  height)
{
    if (this._cachedWidth == width && this._cachedHeight == height)
    {
        // Already in the desired size
        return;
    }
    this._setPanelDimensions(width, height);
    this._cachedWidth = width;
    this._cachedHeight = height;
};

dockspawn.PanelContainer.prototype._setPanelDimensions = function(width, height)
{
    this.elementTitle.style.width = width + "px";
    this.elementContentHost.style.width = width + "px";
    this.elementContent.style.width = width + "px";
    this.elementPanel.style.width = width + "px";

    var titleBarHeight = this.elementTitle.clientHeight;
    var contentHeight = height - titleBarHeight;
    this.elementContentHost.style.height = contentHeight + "px";
    this.elementContent.style.height = contentHeight + "px";
    this.elementPanel.style.height = height + "px";
};

dockspawn.PanelContainer.prototype.setTitle = function(title)
{
    this.title = title;
    this._updateTitle();
    if (this.onTitleChanged)
        this.onTitleChanged(this, title);
};

dockspawn.PanelContainer.prototype.setTitleIcon = function(iconName)
{
    this.iconName = iconName;
    this._updateTitle();
};

dockspawn.PanelContainer.prototype._updateTitle = function()
{
    this.elementTitleText.innerHTML = '<i class="' + this.iconName + '"></i> ' + this.title;
};

dockspawn.PanelContainer.prototype.getRawTitle = function()
{
    return this.elementTitleText.innerHTML;
};

dockspawn.PanelContainer.prototype.performLayout = function(children)
{
};

dockspawn.PanelContainer.prototype.onCloseButtonClicked = function(e)
{
    if (this.floatingDialog)
        this.floatingDialog.destroy();
    else
    {
        this.performUndock();
        this.destroy();
    }
};




dockspawn.VerticalDockContainer = function(dockManager, childContainers)
{
    this.stackedVertical = true;
    dockspawn.SplitterDockContainer.call(this, getNextId("vertical_splitter_"), dockManager, childContainers);
    this.containerType = "vertical";
};
dockspawn.VerticalDockContainer.prototype = new dockspawn.SplitterDockContainer();
dockspawn.VerticalDockContainer.prototype.constructor = dockspawn.VerticalDockContainer;


dockspawn.SplitterBar = function(previousContainer, nextContainer, stackedVertical)
{
    this.previousContainer = previousContainer; // The panel to the left/top side of the bar, depending on the bar orientation
    this.nextContainer = nextContainer;         // The panel to the right/bottom side of the bar, depending on the bar orientation
    this.stackedVertical = stackedVertical;
    this.barElement = document.createElement('div');
    this.barElement.classList.add(stackedVertical ? "splitbar-horizontal" : "splitbar-vertical");
    this.mouseDownHandler = new dockspawn.EventHandler(this.barElement, 'mousedown', this.onMouseDown.bind(this));
    // The feasible drag range is derived from the whole tree's constraints;
    // the legacy fixed pixel minimum is kept only as a fallback.
    this.minPanelSize = 0;
    this.readyToProcessNextDrag = true;
};

dockspawn.SplitterBar.prototype.onMouseDown = function(e)
{
    this._startDragging(e);
};

dockspawn.SplitterBar.prototype.onMouseUp = function(e)
{
    this._stopDragging(e);
};

dockspawn.SplitterBar.prototype.onMouseMoved = function(e)
{
    if (!this.readyToProcessNextDrag)
        return;
    this.readyToProcessNextDrag = false;

    var dockManager = this.previousContainer.dockManager;
    dockManager.suspendLayout();
    var dx = e.pageX - this.previousMouseEvent.pageX;
    var dy = e.pageY - this.previousMouseEvent.pageY;
    this._performDrag(dx, dy);
    this.previousMouseEvent = e;
    this.readyToProcessNextDrag = true;
    dockManager.resumeLayout();
};

dockspawn.SplitterBar.prototype._performDrag = function(dx, dy)
{
    // The manager solves the whole tree, clamps the movement to the feasible
    // interval of both subtrees and never produces negative sizes.
    var dockManager = this.previousContainer.dockManager;
    if (dockManager && typeof dockManager.dragSplitter === 'function')
    {
        dockManager.dragSplitter(this, dx, dy);
        return;
    }

    var previousWidth = this.previousContainer.containerElement.clientWidth;
    var previousHeight = this.previousContainer.containerElement.clientHeight;
    var nextWidth = this.nextContainer.containerElement.clientWidth;
    var nextHeight = this.nextContainer.containerElement.clientHeight;

    var previousPanelSize = this.stackedVertical ? previousHeight : previousWidth;
    var nextPanelSize = this.stackedVertical ? nextHeight : nextWidth;
    var deltaMovement = this.stackedVertical ? dy : dx;
    var newPreviousPanelSize = previousPanelSize + deltaMovement;
    var newNextPanelSize = nextPanelSize - deltaMovement;

    if (newPreviousPanelSize < this.minPanelSize || newNextPanelSize < this.minPanelSize)
    {
        // One of the panels is smaller than it should be.
        // In that case, check if the small panel's size is being increased
        var continueProcessing = (newPreviousPanelSize < this.minPanelSize && newPreviousPanelSize > previousPanelSize) ||
            (newNextPanelSize < this.minPanelSize && newNextPanelSize > nextPanelSize);

        if (!continueProcessing)
            return;
    }

    if (this.stackedVertical)
    {
        this.previousContainer.resize(previousWidth, newPreviousPanelSize);
        this.nextContainer.resize(nextWidth, newNextPanelSize);
    }
    else
    {
        this.previousContainer.resize(newPreviousPanelSize, previousHeight);
        this.nextContainer.resize(newNextPanelSize, nextHeight);
    }
};

dockspawn.SplitterBar.prototype._startDragging = function(e)
{
    disableGlobalTextSelection();
    if (this.mouseMovedHandler)
    {
        this.mouseMovedHandler.cancel();
        delete this.mouseMovedHandler;
    }
    if (this.mouseUpHandler)
    {
        this.mouseUpHandler.cancel();
        delete this.mouseUpHandler;
    }
    this.mouseMovedHandler = new dockspawn.EventHandler(window, 'mousemove', this.onMouseMoved.bind(this));
    this.mouseUpHandler = new dockspawn.EventHandler(window, 'mouseup', this.onMouseUp.bind(this));
    this.previousMouseEvent = e;
};

dockspawn.SplitterBar.prototype._stopDragging = function(e)
{
    enableGlobalTextSelection();
    document.body.classList.remove("disable-selection");
    if (this.mouseMovedHandler)
    {
        this.mouseMovedHandler.cancel();
        delete this.mouseMovedHandler;
    }
    if (this.mouseUpHandler)
    {
        this.mouseUpHandler.cancel();
        delete this.mouseUpHandler;
    }

    // A committed drag updates only this pair of children's preferences.
    var dockManager = this.previousContainer.dockManager;
    if (dockManager && typeof dockManager.commitSplitterDrag === 'function')
        dockManager.commitSplitterDrag(this);
};



/**
 * Deserializes the dock layout hierarchy from JSON and creates a dock hierarhcy graph
 */
dockspawn.DockGraphDeserializer = function(dockManager)
{
    this.dockManager = dockManager;
};

dockspawn.DockGraphDeserializer.prototype.deserialize = function(json)
{
    var graphInfo = JSON.parse(_json);
    var model = new dockspawn.DockModel();
    model.rootNode = this._buildGraph(graphInfo);
    return model;
};

dockspawn.DockGraphDeserializer.prototype._buildGraph = function(nodeInfo)
{
    var childrenInfo = nodeInfo.children;
    var children = [];
    var self = this;
    childrenInfo.forEach(function(childInfo)
    {
        var childNode = self._buildGraph(childInfo);
        children.push(childNode);
    });

    // Build the container owned by this node
    var container = this._createContainer(nodeInfo, children);

    // Build the node for this container and attach it's children
    var node = new dockspawn.DockNode(container);
    node.children = children;
    node.children.forEach(function(childNode) { childNode.parent = node; });

    return node;
};

dockspawn.DockGraphDeserializer.prototype._createContainer = function(nodeInfo, children)
{
    var containerType = nodeInfo.containerType;
    var containerState = nodeInfo.state;
    var container;

    var childContainers = [];
    children.forEach(function(childNode) { childContainers.push(childNode.container); });
    childContainers = [];

    if (containerType == "panel")
        container = new dockspawn.PanelContainer.loadFromState(containerState, this.dockManager);
    else if (containerType == "horizontal")
        container = new dockspawn.HorizontalDockContainer(this.dockManager, childContainers);
    else if (containerType == "vertical")
        container = new dockspawn.VerticalDockContainer(this.dockManager, childContainers);
    else if (containerType == "fill")
    {
        // Check if this is a document manager

        // TODO: Layout engine compares the string "fill", so cannot create another subclass type
        // called document_manager and have to resort to this hack. use RTTI in layout engine
        var typeDocumentManager = containerState.documentManager;
        if (typeDocumentManager)
            container = new DocumentManagerContainer(this.dockManager);
        else
            container = new dockspawn.FillDockContainer(this.dockManager);
    }
    else
        throw new dockspawn.Exception("Cannot create dock container of unknown type: " + containerType);

    // Restore the state of the container
    container.loadState(containerState);
    container.performLayout(childContainers);
    return container;
};

/**
 * The serializer saves / loads the state of the dock layout hierarchy
 */
dockspawn.DockGraphSerializer = function()
{
};

dockspawn.DockGraphSerializer.prototype.serialize = function(model)
{
    var graphInfo = this._buildGraphInfo(model.rootNode);
    return JSON.stringify(graphInfo);
};

dockspawn.DockGraphSerializer.prototype._buildGraphInfo = function(node)
{
    var nodeState = {};
    node.container.saveState(nodeState);

    var childrenInfo = [];
    var self = this;
    node.childNodes.forEach(function(childNode) {
        childrenInfo.push(self._buildGraphInfo(childNode));
    });

    var nodeInfo = {};
    nodeInfo.containerType = node.container.containerType;
    nodeInfo.state = nodeState;
    nodeInfo.children = childrenInfo;
    return nodeInfo;
};


function getPixels(pixels)
{
    if (pixels == null)
        return 0;
    return parseInt(pixels.replace("px", ""));
}

function disableGlobalTextSelection()
{
    document.body.classList.add("disable-selection");
}

function enableGlobalTextSelection()
{
    document.body.classList.remove("disable-selection");
}

function isPointInsideNode(px, py, node)
{
    var element = node.container.containerElement;
    var x = element.offsetLeft;
    var y = element.offsetTop;
    var width = element.clientWidth;
    var height = element.clientHeight;

    return (px >= x && px <= x + width && py >= y && py <= y + height);
}

function Rectangle()
{
//    num x;
//    num y;
//    num width;
//    num height;
}

function getNextId(prefix)
{
    return prefix + getNextId.counter++;
}
getNextId.counter = 0;

function removeNode(node)
{
    if (node.parentNode == null)
        return false;
    node.parentNode.removeChild(node);
    return true;
}

function Point(x, y)
{
    this.x = x;
    this.y = y;
}

dockspawn.EventHandler = function(source, eventName, target)
{
    // wrap the target
    this.target = target;
    this.eventName = eventName;
    this.source = source;

    this.source.addEventListener(eventName, this.target);
};

dockspawn.EventHandler.prototype.cancel = function()
{
    this.source.removeEventListener(this.eventName, this.target)
};

/**
 * Listens for events on the [element] and notifies the [listener]
 * if an undock event has been invoked.  An undock event is invoked
 * when the user clicks on the event and drags is beyond the
 * specified [thresholdPixels]
 */
dockspawn.UndockInitiator = function(element, listener, thresholdPixels)
{
    if (!thresholdPixels)
        thresholdPixels = 10;

    this.element = element;
    this.listener = listener;
    this.thresholdPixels = thresholdPixels;
    this._enabled = false;
};

Object.defineProperty(dockspawn.UndockInitiator.prototype, "enabled", {
    get: function() { return this._enabled; },
    set: function(value)
    {
        this._enabled = value;
        if (this._enabled)
        {
            if (this.mouseDownHandler)
            {
                this.mouseDownHandler.cancel();
                delete this.mouseDownHandler;
            }
            this.mouseDownHandler = new dockspawn.EventHandler(this.element, 'mousedown', this.onMouseDown.bind(this));
        }
        else
        {
            if (this.mouseDownHandler)
            {
                this.mouseDownHandler.cancel();
                delete this.mouseDownHandler;
            }
            if (this.mouseUpHandler)
            {
                this.mouseUpHandler.cancel();
                delete this.mouseUpHandler;
            }
            if (this.mouseMoveHandler)
            {
                this.mouseMoveHandler.cancel();
                delete this.mouseMoveHandler;
            }
        }
    }
});

dockspawn.UndockInitiator.prototype.onMouseDown = function(e)
{
    // Make sure we dont do this on floating dialogs
    if (this.enabled)
    {
        if (this.mouseUpHandler)
        {
            this.mouseUpHandler.cancel();
            delete this.mouseUpHandler;
        }
        if (this.mouseMoveHandler)
        {
            this.mouseMoveHandler.cancel();
            delete this.mouseMoveHandler;
        }
        this.mouseUpHandler = new dockspawn.EventHandler(window, 'mouseup', this.onMouseUp.bind(this));
        this.mouseMoveHandler = new dockspawn.EventHandler(window, 'mousemove', this.onMouseMove.bind(this));
        this.dragStartPosition = new Point(e.pageX, e.pageY);
    }
};

dockspawn.UndockInitiator.prototype.onMouseUp = function(e)
{
    if (this.mouseUpHandler)
    {
        this.mouseUpHandler.cancel();
        delete this.mouseUpHandler;
    }
    if (this.mouseMoveHandler)
    {
        this.mouseMoveHandler.cancel();
        delete this.mouseMoveHandler;
    }
};

dockspawn.UndockInitiator.prototype.onMouseMove = function(e)
{
    var position = new Point(e.pageX, e.pageY);
    var dx = position.x - this.dragStartPosition.x;
    var dy = position.y - this.dragStartPosition.y;
    var distance = Math.sqrt(dx * dx + dy * dy);

    if (distance > this.thresholdPixels)
    {
        this.enabled = false;
        this._requestUndock(e);
    }
};

dockspawn.UndockInitiator.prototype._requestUndock = function(e)
{
    var dragOffsetX = this.dragStartPosition.x - this.element.offsetLeft;
    var dragOffsetY = this.dragStartPosition.y - this.element.offsetTop;
    var dragOffset = new Point(dragOffsetX, dragOffsetY);
    this.listener(e, dragOffset);
};



})();
