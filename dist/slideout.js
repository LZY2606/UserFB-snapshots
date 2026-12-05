(function (root, factory) {
  if (typeof module === "object" && module.exports) {
    module.exports = factory();
  } else if (typeof define === "function" && define.amd) {
    define([], factory);
  } else {
    (root || this).Slideout = factory();
  }
}(typeof self !== "undefined" ? self : this, function () {
"use strict";
var Slideout = (function() {
  var __getOwnPropNames = Object.getOwnPropertyNames;
  var __commonJS = function(cb, mod) {
    return function __require() {
      return mod || (0, cb[__getOwnPropNames(cb)[0]])((mod = { exports: {} }).exports, mod), mod.exports;
    };
  };

  // node_modules/decouple/index.js
  var require_decouple = __commonJS({
    "node_modules/decouple/index.js": function(exports, module) {
      "use strict";
      var requestAnimFrame = (function() {
        return window.requestAnimationFrame || window.webkitRequestAnimationFrame || function(callback) {
          window.setTimeout(callback, 1e3 / 60);
        };
      })();
      function decouple(node, event, fn) {
        var eve, tracking = false;
        function captureEvent(e) {
          eve = e;
          track();
        }
        function track() {
          if (!tracking) {
            requestAnimFrame(update);
            tracking = true;
          }
        }
        function update() {
          fn.call(node, eve);
          tracking = false;
        }
        node.addEventListener(event, captureEvent, false);
        return captureEvent;
      }
      module.exports = decouple;
    }
  });

  // node_modules/emitter/dist/index.js
  var require_dist = __commonJS({
    "node_modules/emitter/dist/index.js": function(exports, module) {
      "use strict";
      var _classCallCheck = function(instance, Constructor) {
        if (!(instance instanceof Constructor)) {
          throw new TypeError("Cannot call a class as a function");
        }
      };
      exports.__esModule = true;
      var Emitter = (function() {
        function Emitter2() {
          _classCallCheck(this, Emitter2);
        }
        Emitter2.prototype.on = function on(event, listener) {
          this._eventCollection = this._eventCollection || {};
          this._eventCollection[event] = this._eventCollection[event] || [];
          this._eventCollection[event].push(listener);
          return this;
        };
        Emitter2.prototype.once = function once(event, listener) {
          var self = this;
          function fn() {
            self.off(event, fn);
            listener.apply(this, arguments);
          }
          fn.listener = listener;
          this.on(event, fn);
          return this;
        };
        Emitter2.prototype.off = function off(event, listener) {
          var listeners = void 0;
          if (!this._eventCollection || !(listeners = this._eventCollection[event])) {
            return this;
          }
          listeners.forEach(function(fn, i) {
            if (fn === listener || fn.listener === listener) {
              listeners.splice(i, 1);
            }
          });
          if (listeners.length === 0) {
            delete this._eventCollection[event];
          }
          return this;
        };
        Emitter2.prototype.emit = function emit(event) {
          var _this = this;
          for (var _len = arguments.length, args = Array(_len > 1 ? _len - 1 : 0), _key = 1; _key < _len; _key++) {
            args[_key - 1] = arguments[_key];
          }
          var listeners = void 0;
          if (!this._eventCollection || !(listeners = this._eventCollection[event])) {
            return this;
          }
          listeners = listeners.slice(0);
          listeners.forEach(function(fn) {
            return fn.apply(_this, args);
          });
          return this;
        };
        return Emitter2;
      })();
      exports["default"] = Emitter;
      module.exports = exports["default"];
    }
  });

  // index.js
  var require_index = __commonJS({
    "index.js": function(exports, module) {
      var decouple = require_decouple();
      var Emitter = require_dist();
      var scrollTimeout;
      var scrolling = false;
      var doc = window.document;
      var html = doc.documentElement;
      var msPointerSupported = window.navigator.msPointerEnabled;
      var touch = {
        "start": msPointerSupported ? "MSPointerDown" : "touchstart",
        "move": msPointerSupported ? "MSPointerMove" : "touchmove",
        "end": msPointerSupported ? "MSPointerUp" : "touchend"
      };
      var prefix = (function prefix2() {
        var regex = /^(Webkit|Khtml|Moz|ms|O)(?=[A-Z])/;
        var styleDeclaration = doc.getElementsByTagName("script")[0].style;
        for (var prop in styleDeclaration) {
          if (regex.test(prop)) {
            return "-" + prop.match(regex)[0].toLowerCase() + "-";
          }
        }
        if ("WebkitOpacity" in styleDeclaration) {
          return "-webkit-";
        }
        if ("KhtmlOpacity" in styleDeclaration) {
          return "-khtml-";
        }
        return "";
      })();
      var PANEL_STYLE_PROPS = [
        "margin-left",
        "margin-right",
        "height",
        "overflow-y",
        "-webkit-overflow-scrolling",
        "transform",
        "-webkit-transform",
        "transition",
        "-webkit-transition"
      ];
      var MENU_STYLE_PROPS = ["width", "display", "height", "overflow-y"];
      function extend(destination, from) {
        for (var prop in from) {
          if (from[prop]) {
            destination[prop] = from[prop];
          }
        }
        return destination;
      }
      function inherits(child, uber) {
        child.prototype = extend(child.prototype || {}, uber.prototype);
      }
      function hasIgnoredElements(el) {
        while (el.parentNode) {
          if (el.getAttribute("data-slideout-ignore") !== null) {
            return el;
          }
          el = el.parentNode;
        }
        return null;
      }
      function parseDockAt(value) {
        if (value === void 0 || value === null || value === "") {
          return null;
        }
        var parsed = typeof value === "number" ? value : parseFloat(value);
        if (!isFinite(parsed) || parsed < 0) {
          return null;
        }
        return parsed;
      }
      function viewportWidth() {
        return window.innerWidth || html.clientWidth || 0;
      }
      function snapshotStyles(el, props) {
        if (!el) {
          return null;
        }
        var snapshot = {};
        for (var i = 0; i < props.length; i += 1) {
          snapshot[props[i]] = {
            value: el.style.getPropertyValue(props[i]),
            priority: el.style.getPropertyPriority(props[i])
          };
        }
        return snapshot;
      }
      function restoreStyles(el, props, snapshot) {
        if (!snapshot) {
          return;
        }
        for (var i = 0; i < props.length; i += 1) {
          var prop = props[i];
          var original = snapshot[prop];
          if (original && original.value) {
            el.style.setProperty(prop, original.value, original.priority);
          } else {
            el.style.removeProperty(prop);
          }
        }
      }
      function Slideout(options) {
        var self = this;
        options = options || {};
        this._startOffsetX = 0;
        this._currentOffsetX = 0;
        this._opening = false;
        this._moved = false;
        this._opened = false;
        this._preventOpen = false;
        this._destroyed = false;
        this._mode = "overlay";
        this._sessionId = 0;
        this._touchSession = -1;
        this._touchId = void 0;
        this._animId = 0;
        this._openTimer = null;
        this._closeTimer = null;
        this._overlayOpened = false;
        this._dockPanelScroll = 0;
        this._dockMenuScroll = 0;
        this._originalStyles = null;
        this._addedDockClass = false;
        this._addedDockSideClass = false;
        this.panel = options.panel;
        this.menu = options.menu;
        this._touch = options.touch === void 0 ? true : options.touch && true;
        this._side = options.side || "left";
        this._easing = options.fx || options.easing || "ease";
        this._duration = parseInt(options.duration, 10) || 300;
        this._tolerance = parseInt(options.tolerance, 10) || 70;
        this._padding = this._translateTo = parseInt(options.padding, 10) || 256;
        this._orientation = this._side === "right" ? -1 : 1;
        this._translateTo *= this._orientation;
        this._dockAt = parseDockAt(options.dockAt);
        this._originalStyles = {
          panel: snapshotStyles(this.panel, PANEL_STYLE_PROPS),
          menu: snapshotStyles(this.menu, MENU_STYLE_PROPS)
        };
        if (!this.panel.classList.contains("slideout-panel")) {
          this.panel.classList.add("slideout-panel");
        }
        this.panel.classList.remove("slideout-panel-" + (this._side === "right" ? "left" : "right"));
        if (!this.panel.classList.contains("slideout-panel-" + this._side)) {
          this.panel.classList.add("slideout-panel-" + this._side);
        }
        if (!this.menu.classList.contains("slideout-menu")) {
          this.menu.classList.add("slideout-menu");
        }
        this.menu.classList.remove("slideout-menu-" + (this._side === "right" ? "left" : "right"));
        if (!this.menu.classList.contains("slideout-menu-" + this._side)) {
          this.menu.classList.add("slideout-menu-" + this._side);
        }
        if (this._touch) {
          this._initTouchEvents();
        }
        if (this._dockAt !== null) {
          this._onResizeFn = function() {
            if (!self._destroyed) {
              self._syncMode(false);
            }
          };
          window.addEventListener("resize", this._onResizeFn, false);
          this._syncMode(true);
        }
      }
      inherits(Slideout, Emitter);
      Slideout.prototype._clearMotion = function() {
        this.panel.style[prefix + "transform"] = this.panel.style.transform = "";
        this.panel.style[prefix + "transition"] = this.panel.style.transition = "";
        this._currentOffsetX = 0;
        return this;
      };
      Slideout.prototype._clearTimers = function() {
        if (this._openTimer !== null) {
          clearTimeout(this._openTimer);
          this._openTimer = null;
        }
        if (this._closeTimer !== null) {
          clearTimeout(this._closeTimer);
          this._closeTimer = null;
        }
        return this;
      };
      Slideout.prototype._invalidateTouches = function() {
        this._sessionId += 1;
        this._touchSession = -1;
        this._touchId = void 0;
        this._moved = false;
        this._opening = false;
        this._preventOpen = true;
        return this;
      };
      Slideout.prototype._addDockClasses = function() {
        if (!html.classList.contains("slideout-docked")) {
          html.classList.add("slideout-docked");
          this._addedDockClass = true;
        }
        if (!html.classList.contains("slideout-docked-" + this._side)) {
          html.classList.add("slideout-docked-" + this._side);
          this._addedDockSideClass = true;
        }
        return this;
      };
      Slideout.prototype._removeDockClasses = function() {
        if (this._addedDockClass) {
          html.classList.remove("slideout-docked");
          this._addedDockClass = false;
        }
        if (this._addedDockSideClass) {
          html.classList.remove("slideout-docked-" + this._side);
          this._addedDockSideClass = false;
        }
        return this;
      };
      Slideout.prototype._enterDocked = function() {
        this._clearTimers();
        this._animId += 1;
        this._invalidateTouches();
        var pageScroll = window.pageYOffset || html.scrollTop || doc.body && doc.body.scrollTop || 0;
        var panelScroll = this.panel.scrollTop;
        var menuVisible = false;
        try {
          menuVisible = window.getComputedStyle(this.menu).display !== "none";
        } catch (e) {
          menuVisible = false;
        }
        var menuScroll = menuVisible ? this.menu.scrollTop : this._dockMenuScroll;
        this._clearMotion();
        this._addDockClasses();
        var winY = pageScroll > 0 ? pageScroll : panelScroll;
        html.classList.remove("slideout-open");
        this.panel.style.setProperty(this._side === "right" ? "margin-right" : "margin-left", this._padding + "px");
        this.panel.style.setProperty("height", "100vh");
        this.panel.style.setProperty("overflow-y", "auto");
        this.panel.style.setProperty("-webkit-overflow-scrolling", "touch");
        this.menu.style.setProperty("display", "block");
        this.menu.style.setProperty("width", this._padding + "px");
        this._opened = false;
        this._mode = "docked";
        this.menu.scrollTop = menuScroll;
        this._dockMenuScroll = this.menu.scrollTop;
        this.panel.scrollTop = winY;
        this._dockPanelScroll = this.panel.scrollTop;
        return this;
      };
      Slideout.prototype._leaveDocked = function() {
        this._clearTimers();
        this._animId += 1;
        this._invalidateTouches();
        this._dockPanelScroll = this.panel.scrollTop;
        this._dockMenuScroll = this.menu.scrollTop;
        this._removeDockClasses();
        restoreStyles(this.panel, PANEL_STYLE_PROPS, this._originalStyles && this._originalStyles.panel);
        restoreStyles(this.menu, MENU_STYLE_PROPS, this._originalStyles && this._originalStyles.menu);
        this._currentOffsetX = 0;
        this._mode = "overlay";
        this._opened = this._overlayOpened;
        try {
          window.scrollTo(0, this._dockPanelScroll);
        } catch (e) {
        }
        if (this._overlayOpened) {
          if (!html.classList.contains("slideout-open")) {
            html.classList.add("slideout-open");
          }
          this._translateXTo(this._translateTo);
          this.menu.scrollTop = this._dockMenuScroll;
        } else {
          html.classList.remove("slideout-open");
        }
        return this;
      };
      Slideout.prototype._syncMode = function(initial) {
        if (this._destroyed || this._dockAt === null) {
          return this;
        }
        var target = viewportWidth() >= this._dockAt ? "docked" : "overlay";
        if (target === this._mode) {
          return this;
        }
        if (target === "docked") {
          this._enterDocked();
        } else {
          this._leaveDocked();
        }
        if (!initial) {
          this.emit("modechange", target);
        }
        return this;
      };
      Slideout.prototype.open = function() {
        var self = this;
        if (this._destroyed || this._mode === "docked") {
          return this;
        }
        this._overlayOpened = true;
        this.emit("beforeopen");
        if (!html.classList.contains("slideout-open")) {
          html.classList.add("slideout-open");
        }
        this._setTransition();
        this._translateXTo(this._translateTo);
        this._opened = true;
        this._clearTimers();
        this._animId += 1;
        var animId = this._animId;
        this._openTimer = setTimeout(function() {
          self._openTimer = null;
          if (self._destroyed || self._animId !== animId || self._mode !== "overlay") {
            return;
          }
          self.panel.style.transition = self.panel.style["-webkit-transition"] = "";
          self.emit("open");
        }, this._duration + 50);
        return this;
      };
      Slideout.prototype.close = function() {
        var self = this;
        if (this._destroyed || this._mode === "docked") {
          return this;
        }
        if (!this.isOpen() && !this._opening) {
          return this;
        }
        this._overlayOpened = false;
        this.emit("beforeclose");
        this._setTransition();
        this._translateXTo(0);
        this._opened = false;
        this._clearTimers();
        this._animId += 1;
        var animId = this._animId;
        this._closeTimer = setTimeout(function() {
          self._closeTimer = null;
          if (self._destroyed || self._animId !== animId || self._mode !== "overlay") {
            return;
          }
          html.classList.remove("slideout-open");
          self.panel.style.transition = self.panel.style["-webkit-transition"] = self.panel.style[prefix + "transform"] = self.panel.style.transform = "";
          self.emit("close");
        }, this._duration + 50);
        return this;
      };
      Slideout.prototype.toggle = function() {
        return this.isOpen() ? this.close() : this.open();
      };
      Slideout.prototype.isOpen = function() {
        return this._opened;
      };
      Slideout.prototype._translateXTo = function(translateX) {
        this._currentOffsetX = translateX;
        this.panel.style[prefix + "transform"] = this.panel.style.transform = "translateX(" + translateX + "px)";
        return this;
      };
      Slideout.prototype._setTransition = function() {
        this.panel.style[prefix + "transition"] = this.panel.style.transition = prefix + "transform " + this._duration + "ms " + this._easing;
        return this;
      };
      Slideout.prototype._initTouchEvents = function() {
        var self = this;
        this._onScrollFn = decouple(doc, "scroll", function() {
          if (!self._moved) {
            clearTimeout(scrollTimeout);
            scrolling = true;
            scrollTimeout = setTimeout(function() {
              scrolling = false;
            }, 250);
          }
        });
        this._preventMove = function(eve) {
          if (self._moved && !self._destroyed && self._mode === "overlay" && self._touchSession === self._sessionId) {
            eve.preventDefault();
          }
        };
        doc.addEventListener(touch.move, this._preventMove);
        this._resetTouchFn = function(eve) {
          if (typeof eve.touches === "undefined") {
            return;
          }
          self._moved = false;
          self._opening = false;
          if (self._destroyed || self._mode !== "overlay" || !eve.touches.length) {
            self._touchSession = -1;
            self._touchId = void 0;
            self._preventOpen = true;
            return;
          }
          self._touchSession = self._sessionId;
          self._touchId = eve.touches[0].identifier;
          self._startOffsetX = eve.touches[0].pageX;
          self._preventOpen = !self._touch || !self.isOpen() && self.menu.clientWidth !== 0;
        };
        this.panel.addEventListener(touch.start, this._resetTouchFn);
        this._onTouchCancelFn = function() {
          if (self._touchSession === self._sessionId) {
            self._moved = false;
            self._opening = false;
          }
        };
        this.panel.addEventListener("touchcancel", this._onTouchCancelFn);
        this._onTouchEndFn = function(eve) {
          if (self._destroyed || self._mode !== "overlay" || self._touchSession !== self._sessionId) {
            return;
          }
          var changed = eve.changedTouches && eve.changedTouches[0];
          if (changed && self._touchId !== void 0 && changed.identifier !== self._touchId) {
            return;
          }
          if (self._moved) {
            self.emit("translateend");
            self._opening && Math.abs(self._currentOffsetX) > self._tolerance ? self.open() : self.close();
          }
          self._moved = false;
          self._touchId = void 0;
        };
        this.panel.addEventListener(touch.end, this._onTouchEndFn);
        this._onTouchMoveFn = function(eve) {
          if (self._destroyed || self._mode !== "overlay" || self._touchSession !== self._sessionId || scrolling || self._preventOpen || typeof eve.touches === "undefined" || hasIgnoredElements(eve.target)) {
            return;
          }
          var currentTouch = eve.touches[0];
          if (!currentTouch || self._touchId !== void 0 && currentTouch.identifier !== self._touchId) {
            return;
          }
          var dif_x = currentTouch.clientX - self._startOffsetX;
          var translateX = self._currentOffsetX = dif_x;
          if (Math.abs(translateX) > self._padding) {
            return;
          }
          if (Math.abs(dif_x) > 20) {
            self._opening = true;
            var oriented_dif_x = dif_x * self._orientation;
            if (self._opened && oriented_dif_x > 0 || !self._opened && oriented_dif_x < 0) {
              return;
            }
            if (!self._moved) {
              self.emit("translatestart");
            }
            if (oriented_dif_x <= 0) {
              translateX = dif_x + self._padding * self._orientation;
              self._opening = false;
            }
            if (!(self._moved && html.classList.contains("slideout-open"))) {
              html.classList.add("slideout-open");
            }
            self.panel.style[prefix + "transform"] = self.panel.style.transform = "translateX(" + translateX + "px)";
            self.emit("translate", translateX);
            self._moved = true;
          }
        };
        this.panel.addEventListener(touch.move, this._onTouchMoveFn);
        return this;
      };
      Slideout.prototype.enableTouch = function() {
        this._touch = true;
        return this;
      };
      Slideout.prototype.disableTouch = function() {
        this._touch = false;
        return this;
      };
      Slideout.prototype.destroy = function() {
        if (this._destroyed) {
          return this;
        }
        this._destroyed = true;
        this._clearTimers();
        this._animId += 1;
        this._invalidateTouches();
        if (this._preventMove) {
          doc.removeEventListener(touch.move, this._preventMove);
        }
        if (this._resetTouchFn) {
          this.panel.removeEventListener(touch.start, this._resetTouchFn);
        }
        if (this._onTouchCancelFn) {
          this.panel.removeEventListener("touchcancel", this._onTouchCancelFn);
        }
        if (this._onTouchEndFn) {
          this.panel.removeEventListener(touch.end, this._onTouchEndFn);
        }
        if (this._onTouchMoveFn) {
          this.panel.removeEventListener(touch.move, this._onTouchMoveFn);
        }
        if (this._onScrollFn) {
          doc.removeEventListener("scroll", this._onScrollFn);
        }
        if (this._onResizeFn) {
          window.removeEventListener("resize", this._onResizeFn, false);
        }
        this._clearMotion();
        this._removeDockClasses();
        restoreStyles(this.panel, PANEL_STYLE_PROPS, this._originalStyles && this._originalStyles.panel);
        restoreStyles(this.menu, MENU_STYLE_PROPS, this._originalStyles && this._originalStyles.menu);
        html.classList.remove("slideout-open");
        this._opened = false;
        this._overlayOpened = false;
        this._mode = "overlay";
        this.open = this.close = function() {
        };
        this.toggle = function() {
          return this;
        };
        return this;
      };
      module.exports = Slideout;
    }
  });
  return require_index();
})();

  return Slideout;
}));
