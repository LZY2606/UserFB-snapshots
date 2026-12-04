(function(){const modules={"lib/components/Alert.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _react = _interopRequireDefault(require("react"));

var _stylize = _interopRequireDefault(require("../utils/stylize"));

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

var classes = (0, _stylize["default"])('Alert', {
  root: {
    width: 12,
    height: 12,
    fill: '#d7b600',
    verticalAlign: -2,
    marginLeft: 4
  }
});

var stopPropagation = function stopPropagation(event) {
  return event.stopPropagation();
};

var _default = function _default() {
  return /*#__PURE__*/_react["default"].createElement("svg", {
    viewBox: "0 0 12 12",
    className: classes.root,
    onClick: stopPropagation
  }, /*#__PURE__*/_react["default"].createElement("path", {
    d: "M6 0a1 1 0 0 1 .89.54l5 9.6A1 1 0 0 1 11 11.6H1a1 1 0 0 1-.89-1.46l5-9.6A1 1 0 0 1 6 0z m-.25 8a.75.75 0 0 0-.75.75v.5c0 .41.34.75.75.75h.5c.41 0 .75-.34.75-.75v-.5A.75.75 0 0 0 6.25 8h-.5z M7 3.7a1 1 0 1 0-2 0v2.6a1 1 0 1 0 2 0V3.7z"
  }));
};

exports["default"] = _default;
},
"lib/components/Area.js":function(require,module,exports){
"use strict";

function _typeof(obj) { "@babel/helpers - typeof"; if (typeof Symbol === "function" && typeof Symbol.iterator === "symbol") { _typeof = function _typeof(obj) { return typeof obj; }; } else { _typeof = function _typeof(obj) { return obj && typeof Symbol === "function" && obj.constructor === Symbol && obj !== Symbol.prototype ? "symbol" : typeof obj; }; } return _typeof(obj); }

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _react = _interopRequireDefault(require("react"));

var _stylize = _interopRequireDefault(require("../utils/stylize"));

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _classCallCheck(instance, Constructor) { if (!(instance instanceof Constructor)) { throw new TypeError("Cannot call a class as a function"); } }

function _defineProperties(target, props) { for (var i = 0; i < props.length; i++) { var descriptor = props[i]; descriptor.enumerable = descriptor.enumerable || false; descriptor.configurable = true; if ("value" in descriptor) descriptor.writable = true; Object.defineProperty(target, descriptor.key, descriptor); } }

function _createClass(Constructor, protoProps, staticProps) { if (protoProps) _defineProperties(Constructor.prototype, protoProps); if (staticProps) _defineProperties(Constructor, staticProps); return Constructor; }

function _inherits(subClass, superClass) { if (typeof superClass !== "function" && superClass !== null) { throw new TypeError("Super expression must either be null or a function"); } subClass.prototype = Object.create(superClass && superClass.prototype, { constructor: { value: subClass, writable: true, configurable: true } }); if (superClass) _setPrototypeOf(subClass, superClass); }

function _setPrototypeOf(o, p) { _setPrototypeOf = Object.setPrototypeOf || function _setPrototypeOf(o, p) { o.__proto__ = p; return o; }; return _setPrototypeOf(o, p); }

function _createSuper(Derived) { var hasNativeReflectConstruct = _isNativeReflectConstruct(); return function _createSuperInternal() { var Super = _getPrototypeOf(Derived), result; if (hasNativeReflectConstruct) { var NewTarget = _getPrototypeOf(this).constructor; result = Reflect.construct(Super, arguments, NewTarget); } else { result = Super.apply(this, arguments); } return _possibleConstructorReturn(this, result); }; }

function _possibleConstructorReturn(self, call) { if (call && (_typeof(call) === "object" || typeof call === "function")) { return call; } else if (call !== void 0) { throw new TypeError("Derived constructors may only return object or undefined"); } return _assertThisInitialized(self); }

function _assertThisInitialized(self) { if (self === void 0) { throw new ReferenceError("this hasn't been initialised - super() hasn't been called"); } return self; }

function _isNativeReflectConstruct() { if (typeof Reflect === "undefined" || !Reflect.construct) return false; if (Reflect.construct.sham) return false; if (typeof Proxy === "function") return true; try { Boolean.prototype.valueOf.call(Reflect.construct(Boolean, [], function () {})); return true; } catch (e) { return false; } }

function _getPrototypeOf(o) { _getPrototypeOf = Object.setPrototypeOf ? Object.getPrototypeOf : function _getPrototypeOf(o) { return o.__proto__ || Object.getPrototypeOf(o); }; return _getPrototypeOf(o); }

function _defineProperty(obj, key, value) { if (key in obj) { Object.defineProperty(obj, key, { value: value, enumerable: true, configurable: true, writable: true }); } else { obj[key] = value; } return obj; }

// =====================================================================================================================
//  D E C L A R A T I O N S
// =====================================================================================================================
var classes = (0, _stylize["default"])('Area', {
  root: {
    fontFamily: 'Consolas, Liberation Mono, Menlo, monospace',
    // synced with StyleEditor's fontFamily
    fontSize: '12px',
    // synced with StyleEditor's fontSize
    resize: 'none',
    verticalAlign: 'middle',
    overflow: 'hidden',
    padding: 2,
    border: 'none',
    outline: 'solid 1px #ccc',
    outlineOffset: '-1px',
    minWidth: 4,
    textDecoration: 'none',
    // to combat `isInvalid` from upstream
    pointerEvents: 'auto !important' // to combat the general lock imposed by StyleEditor

  }
}); // =====================================================================================================================
//  C O M P O N E N T
// =====================================================================================================================

var Area = /*#__PURE__*/function (_React$PureComponent) {
  _inherits(Area, _React$PureComponent);

  var _super = _createSuper(Area);

  function Area() {
    var _this;

    _classCallCheck(this, Area);

    for (var _len = arguments.length, args = new Array(_len), _key = 0; _key < _len; _key++) {
      args[_key] = arguments[_key];
    }

    _this = _super.call.apply(_super, [this].concat(args));

    _defineProperty(_assertThisInitialized(_this), "ref", /*#__PURE__*/_react["default"].createRef());

    _defineProperty(_assertThisInitialized(_this), "autoSize", function () {
      var textarea = _this.ref.current;
      textarea.style.whiteSpace = 'noWrap';
      textarea.style.width = '0';
      textarea.style.height = '0';
      var w = textarea.scrollWidth;
      var previousElement = textarea.previousElementSibling;
      var offset = 0;

      if (previousElement) {
        offset = previousElement.offsetLeft + previousElement.offsetWidth;
      }

      if (offset + w > textarea.parentNode.offsetWidth) {
        textarea.style.whiteSpace = 'normal';
        textarea.style.display = 'block';
        textarea.style.width = '100%';
      } else {
        textarea.style.display = 'inline-block';
        textarea.style.width = textarea.scrollWidth + 2 + 'px';
      }

      textarea.style.height = textarea.scrollHeight + 'px';
    });

    _defineProperty(_assertThisInitialized(_this), "onClick", function (event) {
      event.stopPropagation(); // prevent upstream handlers that would cause a blur
    });

    _defineProperty(_assertThisInitialized(_this), "onChange", function (event) {
      event.stopPropagation(); // we're handling the change manually and this event collides with us upstream

      _this.autoSize();

      var _this$props = _this.props,
          onChange = _this$props.onChange,
          id = _this$props.id,
          payloadProperty = _this$props.payloadProperty;
      onChange(id, _defineProperty({}, payloadProperty, event.currentTarget.value));
    });

    _defineProperty(_assertThisInitialized(_this), "onBlur", function (event) {
      var _this$props2 = _this.props,
          onBlur = _this$props2.onBlur,
          id = _this$props2.id,
          payloadProperty = _this$props2.payloadProperty;
      onBlur(id, _defineProperty({}, payloadProperty, event.currentTarget.value));
    });

    _defineProperty(_assertThisInitialized(_this), "onKeyDown", function (event) {
      // console.log(event.key);
      switch (event.key) {
        case 'Enter':
          if (event.shiftKey) {
            return; // allow Shift+Enter
          }

          _this.onBlur(event);

          cancelEvent(event);
          return;

        case 'Escape':
          event.currentTarget.value = _this.props.defaultValue;

          _this.onChange(event);

          _this.onBlur(event);

          cancelEvent(event);
          break;

        default:
          break;
        // allow any other characters
      }
    });

    return _this;
  }

  _createClass(Area, [{
    key: "render",
    value:
    /**
     *
     */
    function render() {
      var defaultValue = this.props.defaultValue;
      return /*#__PURE__*/_react["default"].createElement("textarea", {
        className: classes.root,
        defaultValue: defaultValue,
        onClick: this.onClick,
        onChange: this.onChange,
        onBlur: this.onBlur,
        onKeyDown: this.onKeyDown,
        ref: this.ref
      });
    }
  }, {
    key: "componentDidMount",
    value: function componentDidMount() {
      var textarea = this.ref.current;
      textarea.focus();
      textarea.select();
      this.autoSize();
    }
    /**
     *
     */

  }]);

  return Area;
}(_react["default"].PureComponent); // =====================================================================================================================
//  H E L P E R S
// =====================================================================================================================

/**
 *
 */


var cancelEvent = function cancelEvent(event) {
  event.preventDefault();
  event.stopPropagation();
}; // =====================================================================================================================
//  D E F I N I T I O N
// =====================================================================================================================


var _default = Area;
exports["default"] = _default;
},
"lib/components/Checkbox.js":function(require,module,exports){
"use strict";

function _typeof(obj) { "@babel/helpers - typeof"; if (typeof Symbol === "function" && typeof Symbol.iterator === "symbol") { _typeof = function _typeof(obj) { return typeof obj; }; } else { _typeof = function _typeof(obj) { return obj && typeof Symbol === "function" && obj.constructor === Symbol && obj !== Symbol.prototype ? "symbol" : typeof obj; }; } return _typeof(obj); }

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _react = _interopRequireDefault(require("react"));

var _cls = _interopRequireDefault(require("../utils/cls"));

var _stylize = _interopRequireDefault(require("../utils/stylize"));

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _classCallCheck(instance, Constructor) { if (!(instance instanceof Constructor)) { throw new TypeError("Cannot call a class as a function"); } }

function _defineProperties(target, props) { for (var i = 0; i < props.length; i++) { var descriptor = props[i]; descriptor.enumerable = descriptor.enumerable || false; descriptor.configurable = true; if ("value" in descriptor) descriptor.writable = true; Object.defineProperty(target, descriptor.key, descriptor); } }

function _createClass(Constructor, protoProps, staticProps) { if (protoProps) _defineProperties(Constructor.prototype, protoProps); if (staticProps) _defineProperties(Constructor, staticProps); return Constructor; }

function _inherits(subClass, superClass) { if (typeof superClass !== "function" && superClass !== null) { throw new TypeError("Super expression must either be null or a function"); } subClass.prototype = Object.create(superClass && superClass.prototype, { constructor: { value: subClass, writable: true, configurable: true } }); if (superClass) _setPrototypeOf(subClass, superClass); }

function _setPrototypeOf(o, p) { _setPrototypeOf = Object.setPrototypeOf || function _setPrototypeOf(o, p) { o.__proto__ = p; return o; }; return _setPrototypeOf(o, p); }

function _createSuper(Derived) { var hasNativeReflectConstruct = _isNativeReflectConstruct(); return function _createSuperInternal() { var Super = _getPrototypeOf(Derived), result; if (hasNativeReflectConstruct) { var NewTarget = _getPrototypeOf(this).constructor; result = Reflect.construct(Super, arguments, NewTarget); } else { result = Super.apply(this, arguments); } return _possibleConstructorReturn(this, result); }; }

function _possibleConstructorReturn(self, call) { if (call && (_typeof(call) === "object" || typeof call === "function")) { return call; } else if (call !== void 0) { throw new TypeError("Derived constructors may only return object or undefined"); } return _assertThisInitialized(self); }

function _assertThisInitialized(self) { if (self === void 0) { throw new ReferenceError("this hasn't been initialised - super() hasn't been called"); } return self; }

function _isNativeReflectConstruct() { if (typeof Reflect === "undefined" || !Reflect.construct) return false; if (Reflect.construct.sham) return false; if (typeof Proxy === "function") return true; try { Boolean.prototype.valueOf.call(Reflect.construct(Boolean, [], function () {})); return true; } catch (e) { return false; } }

function _getPrototypeOf(o) { _getPrototypeOf = Object.setPrototypeOf ? Object.getPrototypeOf : function _getPrototypeOf(o) { return o.__proto__ || Object.getPrototypeOf(o); }; return _getPrototypeOf(o); }

function _defineProperty(obj, key, value) { if (key in obj) { Object.defineProperty(obj, key, { value: value, enumerable: true, configurable: true, writable: true }); } else { obj[key] = value; } return obj; }

// =====================================================================================================================
//  D E C L A R A T I O N S
// =====================================================================================================================
var classes = (0, _stylize["default"])('Checkbox', {
  root: {
    position: 'relative',
    display: 'inline-block',
    verticalAlign: 'middle',
    marginTop: -2,
    marginRight: 4,
    width: 12,
    height: 12,
    border: 'solid 1px #333333',
    userSelect: 'none'
  },
  checked: {
    '&:after': {
      position: 'absolute',
      content: '""',
      left: 3,
      top: 0,
      width: 3,
      height: 7,
      border: 'solid 1px #000',
      borderTop: 'none',
      borderLeft: 'none',
      transform: 'rotate(45deg)'
    }
  },
  mixed: {
    // currently unused
    '&:after': {
      position: 'absolute',
      content: '""',
      left: 2,
      top: 2,
      width: 6,
      height: 6,
      background: '#333'
    }
  }
}); // =====================================================================================================================
//  C O M P O N E N T
// =====================================================================================================================

var Checkbox = /*#__PURE__*/function (_React$PureComponent) {
  _inherits(Checkbox, _React$PureComponent);

  var _super = _createSuper(Checkbox);

  function Checkbox() {
    var _this;

    _classCallCheck(this, Checkbox);

    for (var _len = arguments.length, args = new Array(_len), _key = 0; _key < _len; _key++) {
      args[_key] = arguments[_key];
    }

    _this = _super.call.apply(_super, [this].concat(args));

    _defineProperty(_assertThisInitialized(_this), "onClick", function (event) {
      event.stopPropagation();
      var _this$props = _this.props,
          onTick = _this$props.onTick,
          id = _this$props.id,
          tick = _this$props.tick;
      onTick(id, [true, false, true][tick]); // 0 => true, 1 => false, 2 => true
    });

    return _this;
  }

  _createClass(Checkbox, [{
    key: "render",
    value:
    /**
     *
     */
    function render() {
      var tick = this.props.tick;
      return /*#__PURE__*/_react["default"].createElement("div", {
        className: (0, _cls["default"])(classes.root, tick === 1 && classes.checked, tick === 2 && classes.mixed),
        onClick: this.onClick
      });
    }
    /**
     *
     */

  }]);

  return Checkbox;
}(_react["default"].PureComponent); // =====================================================================================================================
//  D E F I N I T I O N
// =====================================================================================================================


Checkbox.defaultProps = {
  tick: 0
};
var _default = Checkbox;
exports["default"] = _default;
},
"lib/components/Comment.js":function(require,module,exports){
"use strict";

function _typeof(obj) { "@babel/helpers - typeof"; if (typeof Symbol === "function" && typeof Symbol.iterator === "symbol") { _typeof = function _typeof(obj) { return typeof obj; }; } else { _typeof = function _typeof(obj) { return obj && typeof Symbol === "function" && obj.constructor === Symbol && obj !== Symbol.prototype ? "symbol" : typeof obj; }; } return _typeof(obj); }

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _react = _interopRequireDefault(require("react"));

var _stylize = _interopRequireDefault(require("../utils/stylize"));

var _clean = _interopRequireDefault(require("../utils/clean"));

var _Checkbox = _interopRequireDefault(require("./Checkbox"));

var _Area = _interopRequireDefault(require("./Area"));

var _COMMON = require("../utils/COMMON");

var _shorten = _interopRequireDefault(require("../utils/shorten"));

var _hasSelection = _interopRequireDefault(require("../utils/hasSelection"));

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _classCallCheck(instance, Constructor) { if (!(instance instanceof Constructor)) { throw new TypeError("Cannot call a class as a function"); } }

function _defineProperties(target, props) { for (var i = 0; i < props.length; i++) { var descriptor = props[i]; descriptor.enumerable = descriptor.enumerable || false; descriptor.configurable = true; if ("value" in descriptor) descriptor.writable = true; Object.defineProperty(target, descriptor.key, descriptor); } }

function _createClass(Constructor, protoProps, staticProps) { if (protoProps) _defineProperties(Constructor.prototype, protoProps); if (staticProps) _defineProperties(Constructor, staticProps); return Constructor; }

function _inherits(subClass, superClass) { if (typeof superClass !== "function" && superClass !== null) { throw new TypeError("Super expression must either be null or a function"); } subClass.prototype = Object.create(superClass && superClass.prototype, { constructor: { value: subClass, writable: true, configurable: true } }); if (superClass) _setPrototypeOf(subClass, superClass); }

function _setPrototypeOf(o, p) { _setPrototypeOf = Object.setPrototypeOf || function _setPrototypeOf(o, p) { o.__proto__ = p; return o; }; return _setPrototypeOf(o, p); }

function _createSuper(Derived) { var hasNativeReflectConstruct = _isNativeReflectConstruct(); return function _createSuperInternal() { var Super = _getPrototypeOf(Derived), result; if (hasNativeReflectConstruct) { var NewTarget = _getPrototypeOf(this).constructor; result = Reflect.construct(Super, arguments, NewTarget); } else { result = Super.apply(this, arguments); } return _possibleConstructorReturn(this, result); }; }

function _possibleConstructorReturn(self, call) { if (call && (_typeof(call) === "object" || typeof call === "function")) { return call; } else if (call !== void 0) { throw new TypeError("Derived constructors may only return object or undefined"); } return _assertThisInitialized(self); }

function _assertThisInitialized(self) { if (self === void 0) { throw new ReferenceError("this hasn't been initialised - super() hasn't been called"); } return self; }

function _isNativeReflectConstruct() { if (typeof Reflect === "undefined" || !Reflect.construct) return false; if (Reflect.construct.sham) return false; if (typeof Proxy === "function") return true; try { Boolean.prototype.valueOf.call(Reflect.construct(Boolean, [], function () {})); return true; } catch (e) { return false; } }

function _getPrototypeOf(o) { _getPrototypeOf = Object.setPrototypeOf ? Object.getPrototypeOf : function _getPrototypeOf(o) { return o.__proto__ || Object.getPrototypeOf(o); }; return _getPrototypeOf(o); }

function _defineProperty(obj, key, value) { if (key in obj) { Object.defineProperty(obj, key, { value: value, enumerable: true, configurable: true, writable: true }); } else { obj[key] = value; } return obj; }

// =====================================================================================================================
//  D E C L A R A T I O N S
// =====================================================================================================================
var classes = (0, _stylize["default"])('Comment', {
  root: {
    color: 'silver',
    padding: '2px 0',
    whiteSpace: 'nowrap',
    overflow: 'hidden',
    textOverflow: 'ellipsis'
  },
  content: {
    cursor: 'text',
    borderBottom: '1px dashed transparent',
    '&:hover': {
      borderBottomColor: 'currentColor'
    }
  },
  after: {
    marginTop: 4
  }
});
var MAX_CHARS_VALUE = 32; // how many characters to display in the value. Protects against giant base64.

var MAX_CHARS_TITLE = 512; // how many characters to display in the tooltip. Protects against giant base64.
// =====================================================================================================================
//  C O M P O N E N T
// =====================================================================================================================

var Comment = /*#__PURE__*/function (_React$PureComponent) {
  _inherits(Comment, _React$PureComponent);

  var _super = _createSuper(Comment);

  function Comment() {
    var _this;

    _classCallCheck(this, Comment);

    for (var _len = arguments.length, args = new Array(_len), _key = 0; _key < _len; _key++) {
      args[_key] = arguments[_key];
    }

    _this = _super.call.apply(_super, [this].concat(args));

    _defineProperty(_assertThisInitialized(_this), "state", {
      isEditingContent: false,
      isEditingAfter: false
    });

    _defineProperty(_assertThisInitialized(_this), "renderArea", function (payloadProperty, defaultValue) {
      var _this$props = _this.props,
          id = _this$props.id,
          onEditChange = _this$props.onEditChange;
      return /*#__PURE__*/_react["default"].createElement(_Area["default"], {
        defaultValue: defaultValue.trim(),
        id: id,
        payloadProperty: payloadProperty,
        onChange: onEditChange,
        onBlur: _this.onAreaBlur
      });
    });

    _defineProperty(_assertThisInitialized(_this), "onContentClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      _this.setState({
        isEditingContent: true
      });

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onCommentClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      _this.setState({
        isEditingAfter: true
      });

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onAreaBlur", function (id, payload) {
      _this.setState({
        isEditingContent: false,
        isEditingAfter: false
      });

      _this.props.onEditEnd(id, payload);
    });

    return _this;
  }

  _createClass(Comment, [{
    key: "render",
    value:
    /**
     *
     */
    function render() {
      var _this$props2 = this.props,
          id = _this$props2.id,
          content = _this$props2.content,
          onTick = _this$props2.onTick;
      var _this$state = this.state,
          isEditingContent = _this$state.isEditingContent,
          isEditingAfter = _this$state.isEditingAfter;
      var cleanContent = (0, _clean["default"])(content);
      var shortContent = cleanContent;
      var shortTitle = '';

      if (cleanContent.length > MAX_CHARS_VALUE) {
        shortContent = (0, _shorten["default"])(cleanContent, MAX_CHARS_VALUE);
        shortTitle = (0, _shorten["default"])(cleanContent, MAX_CHARS_TITLE);
      }

      return /*#__PURE__*/_react["default"].createElement("div", {
        className: classes.root,
        onClick: this.onCommentClick
      }, /*#__PURE__*/_react["default"].createElement(_Checkbox["default"], {
        id: id,
        tick: 0,
        onTick: onTick
      }), isEditingContent ? this.renderArea('content', content) : /*#__PURE__*/_react["default"].createElement("span", {
        className: classes.content,
        title: shortTitle,
        onClick: this.onContentClick
      }, '/*' + shortContent + '*/'), isEditingAfter && /*#__PURE__*/_react["default"].createElement("div", {
        className: classes.after
      }, /*#__PURE__*/_react["default"].createElement(_Checkbox["default"], {
        tick: 1
      }), this.renderArea(_COMMON.AFTER, '')));
    }
    /**
     *
     */

  }]);

  return Comment;
}(_react["default"].PureComponent); // =====================================================================================================================
//  D E F I N I T I O N
// =====================================================================================================================


var _default = Comment;
exports["default"] = _default;
},
"lib/components/Declaration.js":function(require,module,exports){
"use strict";

function _typeof(obj) { "@babel/helpers - typeof"; if (typeof Symbol === "function" && typeof Symbol.iterator === "symbol") { _typeof = function _typeof(obj) { return typeof obj; }; } else { _typeof = function _typeof(obj) { return obj && typeof Symbol === "function" && obj.constructor === Symbol && obj !== Symbol.prototype ? "symbol" : typeof obj; }; } return _typeof(obj); }

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _react = _interopRequireDefault(require("react"));

var _cls = _interopRequireDefault(require("../utils/cls"));

var _stylize = _interopRequireDefault(require("../utils/stylize"));

var _clean = _interopRequireDefault(require("../utils/clean"));

var _shorten = _interopRequireDefault(require("../utils/shorten"));

var _Checkbox = _interopRequireDefault(require("./Checkbox"));

var _Area = _interopRequireDefault(require("./Area"));

var _COMMON = require("../utils/COMMON");

var _Alert = _interopRequireDefault(require("./Alert"));

var _hasSelection = _interopRequireDefault(require("../utils/hasSelection"));

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _classCallCheck(instance, Constructor) { if (!(instance instanceof Constructor)) { throw new TypeError("Cannot call a class as a function"); } }

function _defineProperties(target, props) { for (var i = 0; i < props.length; i++) { var descriptor = props[i]; descriptor.enumerable = descriptor.enumerable || false; descriptor.configurable = true; if ("value" in descriptor) descriptor.writable = true; Object.defineProperty(target, descriptor.key, descriptor); } }

function _createClass(Constructor, protoProps, staticProps) { if (protoProps) _defineProperties(Constructor.prototype, protoProps); if (staticProps) _defineProperties(Constructor, staticProps); return Constructor; }

function _inherits(subClass, superClass) { if (typeof superClass !== "function" && superClass !== null) { throw new TypeError("Super expression must either be null or a function"); } subClass.prototype = Object.create(superClass && superClass.prototype, { constructor: { value: subClass, writable: true, configurable: true } }); if (superClass) _setPrototypeOf(subClass, superClass); }

function _setPrototypeOf(o, p) { _setPrototypeOf = Object.setPrototypeOf || function _setPrototypeOf(o, p) { o.__proto__ = p; return o; }; return _setPrototypeOf(o, p); }

function _createSuper(Derived) { var hasNativeReflectConstruct = _isNativeReflectConstruct(); return function _createSuperInternal() { var Super = _getPrototypeOf(Derived), result; if (hasNativeReflectConstruct) { var NewTarget = _getPrototypeOf(this).constructor; result = Reflect.construct(Super, arguments, NewTarget); } else { result = Super.apply(this, arguments); } return _possibleConstructorReturn(this, result); }; }

function _possibleConstructorReturn(self, call) { if (call && (_typeof(call) === "object" || typeof call === "function")) { return call; } else if (call !== void 0) { throw new TypeError("Derived constructors may only return object or undefined"); } return _assertThisInitialized(self); }

function _assertThisInitialized(self) { if (self === void 0) { throw new ReferenceError("this hasn't been initialised - super() hasn't been called"); } return self; }

function _isNativeReflectConstruct() { if (typeof Reflect === "undefined" || !Reflect.construct) return false; if (Reflect.construct.sham) return false; if (typeof Proxy === "function") return true; try { Boolean.prototype.valueOf.call(Reflect.construct(Boolean, [], function () {})); return true; } catch (e) { return false; } }

function _getPrototypeOf(o) { _getPrototypeOf = Object.setPrototypeOf ? Object.getPrototypeOf : function _getPrototypeOf(o) { return o.__proto__ || Object.getPrototypeOf(o); }; return _getPrototypeOf(o); }

function _defineProperty(obj, key, value) { if (key in obj) { Object.defineProperty(obj, key, { value: value, enumerable: true, configurable: true, writable: true }); } else { obj[key] = value; } return obj; }

// =====================================================================================================================
//  D E C L A R A T I O N S
// =====================================================================================================================
var classes = (0, _stylize["default"])('Declaration', {
  root: {
    padding: '2px 0',
    whiteSpace: 'nowrap',
    overflow: 'hidden',
    textOverflow: 'ellipsis'
  },
  property: {
    color: 'rgb(0, 116, 232)',
    // Firefox
    cursor: 'text',
    borderBottom: '1px dashed transparent',
    '&:hover': {
      borderBottomColor: 'currentColor'
    }
  },
  value: {
    color: 'rgb(221, 0, 169)',
    // Firefox
    cursor: 'text',
    borderBottom: '1px dashed transparent',
    '&:hover': {
      borderBottomColor: 'currentColor'
    }
  },
  isEmpty: {
    padding: '0 6px',
    background: '#eee',
    '&:hover': {
      background: '#ddd'
    }
  },
  after: {
    marginTop: 6
  },
  isInvalid: {
    textDecoration: 'line-through',
    textDecorationColor: '#939395'
  }
});
var MAX_CHARS_VALUE = 32; // how many characters to display in the value. Protects against giant base64.

var MAX_CHARS_TITLE = 512; // how many characters to display in the tooltip. Protects against giant base64.
// =====================================================================================================================
//  C O M P O N E N T
// =====================================================================================================================

var Declaration = /*#__PURE__*/function (_React$PureComponent) {
  _inherits(Declaration, _React$PureComponent);

  var _super = _createSuper(Declaration);

  function Declaration() {
    var _this;

    _classCallCheck(this, Declaration);

    for (var _len = arguments.length, args = new Array(_len), _key = 0; _key < _len; _key++) {
      args[_key] = arguments[_key];
    }

    _this = _super.call.apply(_super, [this].concat(args));

    _defineProperty(_assertThisInitialized(_this), "state", {
      isEditingProperty: false,
      isEditingValue: false,
      isEditingAfter: false
    });

    _defineProperty(_assertThisInitialized(_this), "renderArea", function (payloadProperty, defaultValue) {
      var _this$props = _this.props,
          id = _this$props.id,
          onEditChange = _this$props.onEditChange;
      return /*#__PURE__*/_react["default"].createElement(_Area["default"], {
        defaultValue: defaultValue.trim(),
        id: id,
        payloadProperty: payloadProperty,
        onChange: onEditChange,
        onBlur: _this.onAreaBlur
      });
    });

    _defineProperty(_assertThisInitialized(_this), "onDeclarationClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      _this.setState({
        isEditingAfter: true
      });

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onPropertyClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      _this.setState({
        isEditingProperty: true
      });

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onValueClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      _this.setState({
        isEditingValue: true
      });

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onAreaBlur", function (id, payload) {
      _this.setState({
        isEditingProperty: false,
        isEditingValue: false,
        isEditingAfter: false
      });

      _this.props.onEditEnd(id, payload);
    });

    return _this;
  }

  _createClass(Declaration, [{
    key: "render",
    value:
    /**
     *
     */
    function render() {
      var _this$props2 = this.props,
          id = _this$props2.id,
          property = _this$props2.property,
          value = _this$props2.value,
          hasColon = _this$props2.hasColon,
          onTick = _this$props2.onTick,
          isValid = _this$props2.isValid;
      var _this$state = this.state,
          isEditingProperty = _this$state.isEditingProperty,
          isEditingValue = _this$state.isEditingValue,
          isEditingAfter = _this$state.isEditingAfter;

      if (!hasColon && !property.trim()) {
        return null;
      }

      var cleanProperty = (0, _clean["default"])(property);
      var cleanValue = (0, _clean["default"])(value);
      var shortValue = cleanValue;
      var shortTitle = '';

      if (cleanValue.length > MAX_CHARS_VALUE) {
        shortValue = (0, _shorten["default"])(cleanValue, MAX_CHARS_VALUE);
        shortTitle = (0, _shorten["default"])(cleanValue, MAX_CHARS_TITLE);
      }

      return /*#__PURE__*/_react["default"].createElement("div", {
        className: (0, _cls["default"])(classes.root, !isValid && classes.isInvalid),
        onClick: this.onDeclarationClick
      }, /*#__PURE__*/_react["default"].createElement(_Checkbox["default"], {
        id: id,
        tick: 1,
        onTick: onTick
      }), isEditingProperty ? this.renderArea('property', property) : /*#__PURE__*/_react["default"].createElement("span", {
        className: (0, _cls["default"])(classes.property, !cleanProperty && classes.isEmpty),
        onClick: this.onPropertyClick
      }, cleanProperty), ': ', isEditingValue ? this.renderArea('value', value) : /*#__PURE__*/_react["default"].createElement("span", {
        className: (0, _cls["default"])(classes.value, !cleanValue && classes.isEmpty),
        onClick: this.onValueClick,
        title: shortTitle
      }, shortValue), ';', !isValid && /*#__PURE__*/_react["default"].createElement(_Alert["default"], null), isEditingAfter && /*#__PURE__*/_react["default"].createElement("div", {
        className: classes.after
      }, /*#__PURE__*/_react["default"].createElement(_Checkbox["default"], {
        tick: 1
      }), this.renderArea(_COMMON.AFTER, '')));
    }
    /**
     *
     */

  }]);

  return Declaration;
}(_react["default"].PureComponent); // =====================================================================================================================
//  D E F I N I T I O N
// =====================================================================================================================


var _default = Declaration;
exports["default"] = _default;
},
"lib/components/Rule.js":function(require,module,exports){
"use strict";

function _typeof(obj) { "@babel/helpers - typeof"; if (typeof Symbol === "function" && typeof Symbol.iterator === "symbol") { _typeof = function _typeof(obj) { return typeof obj; }; } else { _typeof = function _typeof(obj) { return obj && typeof Symbol === "function" && obj.constructor === Symbol && obj !== Symbol.prototype ? "symbol" : typeof obj; }; } return _typeof(obj); }

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _react = _interopRequireDefault(require("react"));

var _COMMON = require("../utils/COMMON");

var _cls = _interopRequireDefault(require("../utils/cls"));

var _Comment = _interopRequireDefault(require("./Comment"));

var _Declaration = _interopRequireDefault(require("./Declaration"));

var _Checkbox = _interopRequireDefault(require("./Checkbox"));

var _stylize = _interopRequireDefault(require("../utils/stylize"));

var _clean = _interopRequireDefault(require("../utils/clean"));

var _Area = _interopRequireDefault(require("./Area"));

var _Alert = _interopRequireDefault(require("./Alert"));

var _hasSelection = _interopRequireDefault(require("../utils/hasSelection"));

var _typeToComponent;

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _extends() { _extends = Object.assign || function (target) { for (var i = 1; i < arguments.length; i++) { var source = arguments[i]; for (var key in source) { if (Object.prototype.hasOwnProperty.call(source, key)) { target[key] = source[key]; } } } return target; }; return _extends.apply(this, arguments); }

function _classCallCheck(instance, Constructor) { if (!(instance instanceof Constructor)) { throw new TypeError("Cannot call a class as a function"); } }

function _defineProperties(target, props) { for (var i = 0; i < props.length; i++) { var descriptor = props[i]; descriptor.enumerable = descriptor.enumerable || false; descriptor.configurable = true; if ("value" in descriptor) descriptor.writable = true; Object.defineProperty(target, descriptor.key, descriptor); } }

function _createClass(Constructor, protoProps, staticProps) { if (protoProps) _defineProperties(Constructor.prototype, protoProps); if (staticProps) _defineProperties(Constructor, staticProps); return Constructor; }

function _inherits(subClass, superClass) { if (typeof superClass !== "function" && superClass !== null) { throw new TypeError("Super expression must either be null or a function"); } subClass.prototype = Object.create(superClass && superClass.prototype, { constructor: { value: subClass, writable: true, configurable: true } }); if (superClass) _setPrototypeOf(subClass, superClass); }

function _setPrototypeOf(o, p) { _setPrototypeOf = Object.setPrototypeOf || function _setPrototypeOf(o, p) { o.__proto__ = p; return o; }; return _setPrototypeOf(o, p); }

function _createSuper(Derived) { var hasNativeReflectConstruct = _isNativeReflectConstruct(); return function _createSuperInternal() { var Super = _getPrototypeOf(Derived), result; if (hasNativeReflectConstruct) { var NewTarget = _getPrototypeOf(this).constructor; result = Reflect.construct(Super, arguments, NewTarget); } else { result = Super.apply(this, arguments); } return _possibleConstructorReturn(this, result); }; }

function _possibleConstructorReturn(self, call) { if (call && (_typeof(call) === "object" || typeof call === "function")) { return call; } else if (call !== void 0) { throw new TypeError("Derived constructors may only return object or undefined"); } return _assertThisInitialized(self); }

function _assertThisInitialized(self) { if (self === void 0) { throw new ReferenceError("this hasn't been initialised - super() hasn't been called"); } return self; }

function _isNativeReflectConstruct() { if (typeof Reflect === "undefined" || !Reflect.construct) return false; if (Reflect.construct.sham) return false; if (typeof Proxy === "function") return true; try { Boolean.prototype.valueOf.call(Reflect.construct(Boolean, [], function () {})); return true; } catch (e) { return false; } }

function _getPrototypeOf(o) { _getPrototypeOf = Object.setPrototypeOf ? Object.getPrototypeOf : function _getPrototypeOf(o) { return o.__proto__ || Object.getPrototypeOf(o); }; return _getPrototypeOf(o); }

function _defineProperty(obj, key, value) { if (key in obj) { Object.defineProperty(obj, key, { value: value, enumerable: true, configurable: true, writable: true }); } else { obj[key] = value; } return obj; }

// =====================================================================================================================
//  D E C L A R A T I O N S
// =====================================================================================================================
var classes = (0, _stylize["default"])('Rule', {
  root: {// background: 'lime',
  },
  header: {
    padding: '2px 0'
  },
  selector: {
    color: 'black',
    cursor: 'text',
    borderBottom: '1px dashed transparent',
    '&:hover': {
      borderBottomColor: 'currentColor'
    }
  },
  block: {
    marginLeft: 16,
    whiteSpace: 'nowrap'
  },
  blockIsTop: {
    marginLeft: 4
  },
  footer: {
    marginBottom: 4
  },
  isEmpty: {
    padding: '0 6px',
    background: '#eee',
    '&:hover': {
      background: '#ddd'
    }
  },
  isInvalid: {
    textDecoration: 'line-through',
    textDecorationColor: '#939395'
  }
}); // =====================================================================================================================
//  C O M P O N E N T
// =====================================================================================================================

var Rule = /*#__PURE__*/function (_React$PureComponent) {
  _inherits(Rule, _React$PureComponent);

  var _super = _createSuper(Rule);

  function Rule() {
    var _this;

    _classCallCheck(this, Rule);

    for (var _len = arguments.length, args = new Array(_len), _key = 0; _key < _len; _key++) {
      args[_key] = arguments[_key];
    }

    _this = _super.call.apply(_super, [this].concat(args));

    _defineProperty(_assertThisInitialized(_this), "state", {
      isEditingSelector: false,
      isEditingBefore: false,
      isEditingAfterBegin: false,
      isEditingAfter: false
    });

    _defineProperty(_assertThisInitialized(_this), "renderArea", function (payloadProperty) {
      var _this$props = _this.props,
          id = _this$props.id,
          onEditChange = _this$props.onEditChange;
      return /*#__PURE__*/_react["default"].createElement("div", null, /*#__PURE__*/_react["default"].createElement(_Checkbox["default"], {
        tick: 1
      }), /*#__PURE__*/_react["default"].createElement(_Area["default"], {
        defaultValue: '',
        id: id,
        payloadProperty: payloadProperty,
        onChange: onEditChange,
        onBlur: _this.onAreaBlur
      }));
    });

    _defineProperty(_assertThisInitialized(_this), "onSelectorClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      _this.setState({
        isEditingSelector: true
      });

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onBraceClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      _this.setState({
        isEditingBefore: true
      });

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onHeaderClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      if (_this.props.hasBraceBegin) {
        _this.setState({
          isEditingAfterBegin: true
        });
      } else {
        _this.setState({
          isEditingAfter: true
        });
      }

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onFooterClick", function (event) {
      if ((0, _hasSelection["default"])()) return;
      event.stopPropagation();

      _this.setState({
        isEditingAfter: true
      });

      _this.props.onEditBegin();
    });

    _defineProperty(_assertThisInitialized(_this), "onAreaBlur", function (id, payload) {
      _this.setState({
        isEditingSelector: false,
        isEditingBefore: false,
        isEditingAfterBegin: false,
        isEditingAfter: false
      });

      _this.props.onEditEnd(id, payload);
    });

    return _this;
  }

  _createClass(Rule, [{
    key: "render",
    value:
    /**
     *
     */
    function render() {
      var _this$props2 = this.props,
          id = _this$props2.id,
          selector = _this$props2.selector,
          hasBraceBegin = _this$props2.hasBraceBegin,
          hasBraceEnd = _this$props2.hasBraceEnd,
          hasSemicolon = _this$props2.hasSemicolon,
          kids = _this$props2.kids,
          isTop = _this$props2.isTop,
          onEditBegin = _this$props2.onEditBegin,
          onEditChange = _this$props2.onEditChange,
          onEditEnd = _this$props2.onEditEnd,
          onTick = _this$props2.onTick,
          isValid = _this$props2.isValid;
      var _this$state = this.state,
          isEditingSelector = _this$state.isEditingSelector,
          isEditingBefore = _this$state.isEditingBefore,
          isEditingAfterBegin = _this$state.isEditingAfterBegin,
          isEditingAfter = _this$state.isEditingAfter;

      if (!kids.length && !selector.trim() && !hasBraceBegin && !hasBraceEnd && !hasSemicolon) {
        return null;
      }

      var cleanSelector = (0, _clean["default"])(selector);
      return /*#__PURE__*/_react["default"].createElement("div", {
        className: classes.root
      }, isEditingBefore && this.renderArea(_COMMON.BEFORE), !isTop && /*#__PURE__*/_react["default"].createElement("div", {
        className: classes.header,
        onClick: this.onHeaderClick
      }, /*#__PURE__*/_react["default"].createElement(_Checkbox["default"], {
        id: id,
        tick: 1,
        onTick: onTick
      }), isEditingSelector ? /*#__PURE__*/_react["default"].createElement(_Area["default"], {
        defaultValue: selector.trim(),
        id: id,
        payloadProperty: 'selector',
        onChange: onEditChange,
        onBlur: this.onAreaBlur
      }) : /*#__PURE__*/_react["default"].createElement("span", {
        className: (0, _cls["default"])(classes.selector, !cleanSelector && classes.isEmpty, !isValid && classes.isInvalid),
        onClick: this.onSelectorClick
      }, cleanSelector), !isValid && /*#__PURE__*/_react["default"].createElement(_Alert["default"], null), !hasSemicolon && /*#__PURE__*/_react["default"].createElement("span", {
        onClick: this.onBraceClick
      }, ' {')), /*#__PURE__*/_react["default"].createElement("div", {
        className: (0, _cls["default"])(classes.block, isTop && classes.blockIsTop)
      }, isEditingAfterBegin && this.renderArea(_COMMON.AFTER_BEGIN), kids.map(function (item) {
        var Component = typeToComponent[item.type];
        return /*#__PURE__*/_react["default"].createElement(Component, _extends({}, item, {
          key: item.id,
          onEditBegin: onEditBegin,
          onEditChange: onEditChange,
          onEditEnd: onEditEnd,
          onTick: onTick
        }));
      })), !isTop && !hasSemicolon && /*#__PURE__*/_react["default"].createElement("div", {
        className: classes.footer,
        onClick: this.onFooterClick
      }, '}'), isEditingAfter && this.renderArea(_COMMON.AFTER));
    }
    /**
     *
     */

  }]);

  return Rule;
}(_react["default"].PureComponent); // =====================================================================================================================
//  D E F I N I T I O N
// =====================================================================================================================


var typeToComponent = (_typeToComponent = {}, _defineProperty(_typeToComponent, _COMMON.ATRULE, Rule), _defineProperty(_typeToComponent, _COMMON.RULE, Rule), _defineProperty(_typeToComponent, _COMMON.DECLARATION, _Declaration["default"]), _defineProperty(_typeToComponent, _COMMON.COMMENT, _Comment["default"]), _typeToComponent);
var _default = Rule;
exports["default"] = _default;
},
"lib/components/ScopedView.js":function(require,module,exports){
"use strict";

/*
 * ScopedView — the media-context override panel.
 *
 * It is a real child of StyleEditor (same React tree, same onChange pipeline):
 * the read model comes from lib/utils/scoped.buildScopeModel over the analyzed
 * rules, and every write calls back into StyleEditor's scope handlers, which
 * use the scoped text surgery + the shared announceOnChange/output path.
 */

var React = require('react');
var stylize = require('../utils/stylize').default;
var cls = require('../utils/cls').default;

var useState = React.useState;
var useEffect = React.useEffect;

var classes = stylize('ScopedView', {
  root: {
    borderTop: '1px dashed silver',
    marginTop: 6,
    paddingTop: 6
  },
  header: {
    display: 'flex',
    alignItems: 'baseline',
    gap: 8,
    marginBottom: 4,
    flexWrap: 'wrap'
  },
  title: {
    fontWeight: 'bold',
    color: 'black'
  },
  scopeSelector: {
    color: 'rgb(0, 116, 232)',
    fontWeight: 'bold'
  },
  contextLine: {
    color: '#555',
    margin: '4px 0 8px'
  },
  branches: {
    display: 'flex',
    flexWrap: 'wrap',
    gap: 4,
    marginBottom: 8
  },
  branch: {
    font: 'inherit',
    fontSize: '12px',
    padding: '2px 8px',
    border: 'solid 1px #bbb',
    background: '#f6f6f6',
    color: 'black',
    cursor: 'pointer',
    borderRadius: 3
  },
  branchActive: {
    background: 'rgb(0, 116, 232)',
    borderColor: 'rgb(0, 116, 232)',
    color: 'white'
  },
  pathTag: {
    opacity: 0.7,
    marginLeft: 4
  },
  error: {
    border: 'solid 1px #d7b600',
    background: '#fff8d6',
    padding: '6px 8px',
    color: '#6b5200',
    borderRadius: 3,
    margin: '6px 0'
  },
  rows: {
    display: 'flex',
    flexDirection: 'column',
    gap: 6
  },
  row: {
    border: 'solid 1px #e3e3e3',
    borderRadius: 4,
    padding: '4px 8px',
    background: '#fcfcfc'
  },
  rowLocal: {
    borderColor: 'rgb(0, 116, 232)',
    background: '#f4f8ff'
  },
  rowHead: {
    display: 'flex',
    alignItems: 'center',
    gap: 8,
    flexWrap: 'wrap'
  },
  propName: {
    color: 'rgb(0, 116, 232)',
    fontWeight: 'bold'
  },
  effValue: {
    color: 'rgb(221, 0, 169)'
  },
  impBadge: {
    background: '#b00020',
    color: 'white',
    fontSize: '10px',
    padding: '0 4px',
    borderRadius: 3
  },
  sourceLine: {
    color: '#666',
    margin: '2px 0'
  },
  superseded: {
    color: '#b00020',
    margin: '2px 0',
    fontWeight: 'bold'
  },
  sourceList: {
    margin: '4px 0',
    paddingLeft: 8,
    borderLeft: '2px solid #e0e0e0',
    display: 'flex',
    flexDirection: 'column',
    gap: 1
  },
  sourceEntry: {
    color: '#777',
    whiteSpace: 'pre-wrap',
    wordBreak: 'break-all'
  },
  sourceRaw: {
    color: '#444'
  },
  sourceMeta: {
    marginLeft: 6,
    color: '#999'
  },
  ownerTag: {
    color: 'rgb(0, 116, 232)'
  },
  editor: {
    display: 'flex',
    alignItems: 'center',
    gap: 8,
    flexWrap: 'wrap',
    marginTop: 4
  },
  input: {
    font: 'inherit',
    fontSize: '12px',
    padding: '2px 4px',
    border: 'solid 1px #ccc',
    outline: 'solid 1px #ccc',
    outlineOffset: '-1px',
    minWidth: 120
  },
  button: {
    font: 'inherit',
    fontSize: '12px',
    padding: '2px 8px',
    border: 'solid 1px rgb(0, 116, 232)',
    background: 'white',
    color: 'rgb(0, 116, 232)',
    cursor: 'pointer',
    borderRadius: 3
  },
  buttonPrimary: {
    background: 'rgb(0, 116, 232)',
    color: 'white'
  },
  buttonDanger: {
    borderColor: '#b00020',
    color: '#b00020'
  },
  localText: {
    color: 'rgb(0, 116, 232)'
  },
  addForm: {
    marginTop: 10,
    borderTop: '1px dashed silver',
    paddingTop: 8,
    display: 'flex',
    gap: 8,
    alignItems: 'center',
    flexWrap: 'wrap'
  },
  addTitle: {
    fontWeight: 'bold'
  },
  hint: {
    color: '#999',
    marginTop: 8
  }
});

function sourceLabel(entry) {
  var where = entry.mediaPath && entry.mediaPath.length ? entry.mediaPath.join(' › ') : '根部';
  return where + ' · 规则 #' + entry.ruleIndex;
}

function stop(event) {
  // Keep panel events from reaching the root div's spread onChange handler.
  if (event && typeof event.stopPropagation === 'function') event.stopPropagation();
}

var ScopeRow = function (props) {
  var row = props.row;
  var localDecl = props.localDecl || null;
  var onCreate = props.onCreate;
  var onUpsert = props.onUpsert;
  var onRemove = props.onRemove;

  var hasLocal = !!localDecl;
  var draftState = useState(hasLocal ? localDecl.value : '');
  var draft = draftState[0];
  var setDraft = draftState[1];
  var impState = useState(hasLocal ? !!localDecl.important : false);
  var draftImportant = impState[0];
  var setDraftImportant = impState[1];

  // Follow externally committed values (controlled echo, branch round-trip).
  useEffect(function () {
    setDraft(hasLocal ? localDecl.value : '');
    setDraftImportant(hasLocal ? !!localDecl.important : false);
  }, [hasLocal, localDecl && localDecl.value, localDecl && localDecl.important]);

  var effective = row.effective;
  var winner = effective.source;
  var localSource = null;
  for (var i = 0; i < row.sources.length; i++) {
    if (row.sources[i].editorOwned) { localSource = row.sources[i]; break; }
  }
  var superseded = hasLocal && winner && winner.editorOwned === false;

  function commitValue(value) {
    if (!hasLocal) return;
    onUpsert(row.key, { value: value != null ? value : draft, important: draftImportant });
  }

  var children = [];

  children.push(React.createElement('div', { className: classes.rowHead, key: 'head' },
    React.createElement('span', { className: classes.propName, 'data-testid': 'row-property' }, row.name),
    effective.important && React.createElement('span', { className: classes.impBadge, 'data-testid': 'effective-important' }, '!important'),
    React.createElement('span', { className: classes.effValue, 'data-testid': 'effective-value', title: effective.value },
      '有效值: ' + (effective.value === '' ? '(空)' : effective.value))
  ));

  children.push(React.createElement('div', {
    className: classes.sourceLine,
    'data-testid': 'effective-source',
    key: 'src'
  }, '来源: ' + sourceLabel(winner) + (winner.editorOwned ? '（本面板规则）' : '')));

  if (superseded) {
    children.push(React.createElement('div', { className: classes.superseded, 'data-testid': 'local-superseded', key: 'warn' },
      '局部值 ' + (localDecl.value || '(空)') + (localDecl.important ? ' !important' : '') +
      ' 被 ' + sourceLabel(winner) + ' 的 ' + (winner.value || '(空)') + (winner.important ? ' !important' : '') + ' 压住'));
  }

  children.push(React.createElement('div', { className: classes.sourceList, 'data-testid': 'source-list', key: 'list' },
    row.sources.map(function (s, idx) {
      return React.createElement('div', {
        className: classes.sourceEntry,
        'data-testid': 'source-entry',
        key: row.key + '-src-' + idx
      },
        React.createElement('code', { className: classes.sourceRaw }, s.name + ': ' + s.rawValue),
        s.important ? React.createElement('strong', null, ' !important') : null,
        React.createElement('span', { className: classes.sourceMeta },
          ' [' + (s.mediaPath.length ? s.mediaPath.join(',') : 'root') + '] 规则#' + s.ruleIndex +
          (s.editorOwned ? React.createElement('span', { className: classes.ownerTag }, ' · 编辑器覆盖') : null))
      );
    })
  ));

  if (!hasLocal) {
    children.push(React.createElement('div', { className: classes.editor, key: 'edit' },
      React.createElement('button', {
        type: 'button',
        className: cls(classes.button, classes.buttonPrimary),
        'data-testid': 'create-override',
        'data-key': row.key,
        onClick: function (event) { stop(event); onCreate(row); }
      }, '局部覆盖（复制当前有效值' + (effective.important ? ' + !important' : '') + '）')));
  } else {
    children.push(React.createElement('div', { className: classes.editor, key: 'edit' },
      React.createElement('label', null,
        '局部值 ',
        React.createElement('input', {
          className: classes.input,
          type: 'text',
          'data-testid': 'local-value',
          value: draft,
          onChange: function (event) { stop(event); setDraft(event.target.value); },
          onBlur: function (event) { stop(event); commitValue(event.currentTarget.value); },
          onKeyDown: function (event) {
            if (event.key === 'Enter' && !event.shiftKey) {
              event.preventDefault();
              commitValue(event.currentTarget.value);
              if (event.currentTarget && event.currentTarget.blur) event.currentTarget.blur();
            }
          }
        })
      ),
      React.createElement('label', null,
        React.createElement('input', {
          type: 'checkbox',
          'data-testid': 'local-important',
          checked: draftImportant,
          onChange: function (event) {
            stop(event);
            var v = event.target.checked;
            setDraftImportant(v);
            onUpsert(row.key, { value: draft, important: v });
          }
        }),
        ' !important'
      ),
      React.createElement('span', { className: classes.localText, 'data-testid': 'local-value-text' },
        '局部: ' + (localDecl.value === '' ? '(空)' : localDecl.value) + (localDecl.important ? ' !important' : '')),
      React.createElement('button', {
        type: 'button',
        className: cls(classes.button, classes.buttonDanger),
        'data-testid': 'remove-override',
        'data-key': row.key,
        onClick: function (event) { stop(event); onRemove(row.key); }
      }, '撤回覆盖')
    ));
  }

  return React.createElement('div', {
    className: cls(classes.row, hasLocal && classes.rowLocal),
    'data-testid': 'scope-row',
    'data-key': row.key
  }, children);
};

var AddPropertyForm = function (props) {
  var onAdd = props.onAdd;
  var nameState = useState('');
  var name = nameState[0];
  var setName = nameState[1];
  var valueState = useState('');
  var value = valueState[0];
  var setValue = valueState[1];
  var impState = useState(false);
  var important = impState[0];
  var setImportant = impState[1];

  function submit(event) {
    if (event) stop(event);
    var trimmedName = name.trim();
    if (!trimmedName) return;
    onAdd({ name: trimmedName, value: value, important: important });
    setName('');
    setValue('');
    setImportant(false);
  }

  return React.createElement('div', { className: classes.addForm, 'data-testid': 'add-property-form' },
    React.createElement('span', { className: classes.addTitle }, '添加属性覆盖:'),
    React.createElement('input', {
      className: classes.input,
      type: 'text',
      'data-testid': 'add-property-name',
      placeholder: '属性名 (如 color / --Tone)',
      value: name,
      onChange: function (e) { stop(e); setName(e.target.value); },
      onKeyDown: function (e) { if (e.key === 'Enter') submit(e); }
    }),
    React.createElement('input', {
      className: classes.input,
      type: 'text',
      'data-testid': 'add-property-value',
      placeholder: '值',
      value: value,
      onChange: function (e) { stop(e); setValue(e.target.value); },
      onKeyDown: function (e) { if (e.key === 'Enter') submit(e); }
    }),
    React.createElement('label', null,
      React.createElement('input', {
        type: 'checkbox',
        'data-testid': 'add-property-important',
        checked: important,
        onChange: function (e) { stop(e); setImportant(e.target.checked); }
      }),
      ' !important'
    ),
    React.createElement('button', {
      type: 'button',
      className: cls(classes.button, classes.buttonPrimary),
      'data-testid': 'add-property-submit',
      onClick: submit
    }, '添加'),
    React.createElement('span', { className: classes.hint }, '每个上下文与选择器只保留一个编辑器规则；同名属性按普通 CSS 忽略大小写，-- 自定义属性保留大小写。')
  );
};

var ScopedView = function (props) {
  var model = props.model;
  var ledgerEntry = props.ledgerEntry || null;
  var onSelectPath = props.onSelectPath;
  var onCreate = props.onCreate;
  var onUpsert = props.onUpsert;
  var onRemove = props.onRemove;
  var onAdd = props.onAdd;

  var ledgerByKey = new Map();
  if (ledgerEntry && ledgerEntry.decls) {
    ledgerEntry.decls.forEach(function (d) { ledgerByKey.set(d.key, d); });
  }

  var branchButtons = [
    React.createElement('button', {
      key: 'branch-root',
      type: 'button',
      'data-testid': 'branch-root',
      className: cls(classes.branch, (!model.path || model.path.length === 0) && classes.branchActive),
      onClick: function (event) { stop(event); onSelectPath([]); }
    }, '整表（根部）', React.createElement('span', { className: classes.pathTag }, '[]'))
  ];

  (model.branches || []).forEach(function (b) {
    var active = model.path && model.path.length === b.path.length && b.path.every(function (v, i) { return model.path[i] === v; });
    branchButtons.push(React.createElement('button', {
      key: 'branch-' + b.path.join('-'),
      type: 'button',
      'data-testid': 'branch-' + b.path.join('-'),
      'data-path': b.path.join(','),
      className: cls(classes.branch, active && classes.branchActive),
      onClick: function (event) { stop(event); onSelectPath(b.path.slice()); }
    },
      React.createElement('span', { style: { paddingLeft: (b.depth * 12) + 'px' } }, b.condition),
      React.createElement('span', { className: classes.pathTag }, '[' + b.path.join(',') + ']')
    ));
  });

  var body;
  if (!model.ok) {
    body = React.createElement('div', { className: classes.error, 'data-testid': 'scope-locate-error', role: 'alert' },
      React.createElement('div', null, '⚠ 媒体上下文定位错误'),
      React.createElement('div', null, model.error),
      React.createElement('div', null, '该路径不存在，已禁止写入且不会回退到根部；请在上方选择一个有效分支。'));
  } else {
    body = React.createElement(React.Fragment, null,
      React.createElement('div', { className: classes.contextLine, 'data-testid': 'scope-context-line' },
        '当前上下文: ', model.contextLabel, ' · mediaPath [', model.path.join(', '), '] · 选择器 "', model.selector, '"'),
      React.createElement('div', { className: classes.rows, 'data-testid': 'scope-rows' },
        model.rows.map(function (row) {
          var owned = !!ledgerByKey.get(row.key);
          // Remount when ownership flips so the local editor seeds from the
          // copied effective value on the very first commit.
          return React.createElement(ScopeRow, {
            key: row.key + (owned ? '::local' : '::inherit'),
            row: row,
            localDecl: ledgerByKey.get(row.key) || null,
            onCreate: onCreate,
            onUpsert: onUpsert,
            onRemove: onRemove
          });
        })),
      React.createElement(AddPropertyForm, { onAdd: onAdd }));
  }

  return React.createElement('div', { className: classes.root, 'data-testid': 'scoped-view' },
    React.createElement('div', { className: classes.header },
      React.createElement('span', { className: classes.title }, '按媒体上下文编辑局部覆盖'),
      React.createElement('span', { className: classes.scopeSelector, 'data-testid': 'scope-selector' }, model.selector)),
    React.createElement('div', { className: classes.branches, 'data-testid': 'branch-switcher', role: 'tablist' }, branchButtons),
    body,
    React.createElement('div', { className: classes.hint },
      '合并规则: 根部及所选路径各级祖先中同选择器规则的直接声明，按源文件顺序收集；同名属性先比 !important，再取靠后者。其他媒体兄弟与更深分支不参与。'));
};

module.exports = ScopedView;
exports["default"] = ScopedView;

},
"lib/components/StyleEditor.js":function(require,module,exports){
"use strict";

function _typeof(obj) { "@babel/helpers - typeof"; if (typeof Symbol === "function" && typeof Symbol.iterator === "symbol") { _typeof = function _typeof(obj) { return typeof obj; }; } else { _typeof = function _typeof(obj) { return obj && typeof Symbol === "function" && obj.constructor === Symbol && obj !== Symbol.prototype ? "symbol" : typeof obj; }; } return _typeof(obj); }

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _react = _interopRequireDefault(require("react"));

var _Rule = _interopRequireDefault(require("./Rule"));

var _Area = _interopRequireDefault(require("./Area"));

var _COMMON = require("../utils/COMMON");

var _stylize = _interopRequireWildcard(require("../utils/stylize"));

var _analyze = _interopRequireDefault(require("../utils/analyze"));

var _modify2 = _interopRequireDefault(require("../utils/modify"));

var _stringify = _interopRequireDefault(require("../utils/stringify"));

var _prettify = _interopRequireDefault(require("../utils/prettify"));

var _ignore = _interopRequireDefault(require("../utils/ignore"));

var _unignore = _interopRequireDefault(require("../utils/unignore"));

var _cls = _interopRequireDefault(require("../utils/cls"));

var _hasSelection = _interopRequireDefault(require("../utils/hasSelection"));

var _ScopedView = _interopRequireDefault(require("./ScopedView"));

var _scoped = require("../utils/scoped");

var _excluded = ["value", "className", "readOnly", "scope"];

function _getRequireWildcardCache(nodeInterop) { if (typeof WeakMap !== "function") return null; var cacheBabelInterop = new WeakMap(); var cacheNodeInterop = new WeakMap(); return (_getRequireWildcardCache = function _getRequireWildcardCache(nodeInterop) { return nodeInterop ? cacheNodeInterop : cacheBabelInterop; })(nodeInterop); }

function _interopRequireWildcard(obj, nodeInterop) { if (!nodeInterop && obj && obj.__esModule) { return obj; } if (obj === null || _typeof(obj) !== "object" && typeof obj !== "function") { return { "default": obj }; } var cache = _getRequireWildcardCache(nodeInterop); if (cache && cache.has(obj)) { return cache.get(obj); } var newObj = {}; var hasPropertyDescriptor = Object.defineProperty && Object.getOwnPropertyDescriptor; for (var key in obj) { if (key !== "default" && Object.prototype.hasOwnProperty.call(obj, key)) { var desc = hasPropertyDescriptor ? Object.getOwnPropertyDescriptor(obj, key) : null; if (desc && (desc.get || desc.set)) { Object.defineProperty(newObj, key, desc); } else { newObj[key] = obj[key]; } } } newObj["default"] = obj; if (cache) { cache.set(obj, newObj); } return newObj; }

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _extends() { _extends = Object.assign || function (target) { for (var i = 1; i < arguments.length; i++) { var source = arguments[i]; for (var key in source) { if (Object.prototype.hasOwnProperty.call(source, key)) { target[key] = source[key]; } } } return target; }; return _extends.apply(this, arguments); }

function _objectWithoutProperties(source, excluded) { if (source == null) return {}; var target = _objectWithoutPropertiesLoose(source, excluded); var key, i; if (Object.getOwnPropertySymbols) { var sourceSymbolKeys = Object.getOwnPropertySymbols(source); for (i = 0; i < sourceSymbolKeys.length; i++) { key = sourceSymbolKeys[i]; if (excluded.indexOf(key) >= 0) continue; if (!Object.prototype.propertyIsEnumerable.call(source, key)) continue; target[key] = source[key]; } } return target; }

function _objectWithoutPropertiesLoose(source, excluded) { if (source == null) return {}; var target = {}; var sourceKeys = Object.keys(source); var key, i; for (i = 0; i < sourceKeys.length; i++) { key = sourceKeys[i]; if (excluded.indexOf(key) >= 0) continue; target[key] = source[key]; } return target; }

function _createForOfIteratorHelper(o, allowArrayLike) { var it = typeof Symbol !== "undefined" && o[Symbol.iterator] || o["@@iterator"]; if (!it) { if (Array.isArray(o) || (it = _unsupportedIterableToArray(o)) || allowArrayLike && o && typeof o.length === "number") { if (it) o = it; var i = 0; var F = function F() {}; return { s: F, n: function n() { if (i >= o.length) return { done: true }; return { done: false, value: o[i++] }; }, e: function e(_e) { throw _e; }, f: F }; } throw new TypeError("Invalid attempt to iterate non-iterable instance.\nIn order to be iterable, non-array objects must have a [Symbol.iterator]() method."); } var normalCompletion = true, didErr = false, err; return { s: function s() { it = it.call(o); }, n: function n() { var step = it.next(); normalCompletion = step.done; return step; }, e: function e(_e2) { didErr = true; err = _e2; }, f: function f() { try { if (!normalCompletion && it["return"] != null) it["return"](); } finally { if (didErr) throw err; } } }; }

function _unsupportedIterableToArray(o, minLen) { if (!o) return; if (typeof o === "string") return _arrayLikeToArray(o, minLen); var n = Object.prototype.toString.call(o).slice(8, -1); if (n === "Object" && o.constructor) n = o.constructor.name; if (n === "Map" || n === "Set") return Array.from(o); if (n === "Arguments" || /^(?:Ui|I)nt(?:8|16|32)(?:Clamped)?Array$/.test(n)) return _arrayLikeToArray(o, minLen); }

function _arrayLikeToArray(arr, len) { if (len == null || len > arr.length) len = arr.length; for (var i = 0, arr2 = new Array(len); i < len; i++) { arr2[i] = arr[i]; } return arr2; }

function _classCallCheck(instance, Constructor) { if (!(instance instanceof Constructor)) { throw new TypeError("Cannot call a class as a function"); } }

function _defineProperties(target, props) { for (var i = 0; i < props.length; i++) { var descriptor = props[i]; descriptor.enumerable = descriptor.enumerable || false; descriptor.configurable = true; if ("value" in descriptor) descriptor.writable = true; Object.defineProperty(target, descriptor.key, descriptor); } }

function _createClass(Constructor, protoProps, staticProps) { if (protoProps) _defineProperties(Constructor.prototype, protoProps); if (staticProps) _defineProperties(Constructor, staticProps); return Constructor; }

function _inherits(subClass, superClass) { if (typeof superClass !== "function" && superClass !== null) { throw new TypeError("Super expression must either be null or a function"); } subClass.prototype = Object.create(superClass && superClass.prototype, { constructor: { value: subClass, writable: true, configurable: true } }); if (superClass) _setPrototypeOf(subClass, superClass); }

function _setPrototypeOf(o, p) { _setPrototypeOf = Object.setPrototypeOf || function _setPrototypeOf(o, p) { o.__proto__ = p; return o; }; return _setPrototypeOf(o, p); }

function _createSuper(Derived) { var hasNativeReflectConstruct = _isNativeReflectConstruct(); return function _createSuperInternal() { var Super = _getPrototypeOf(Derived), result; if (hasNativeReflectConstruct) { var NewTarget = _getPrototypeOf(this).constructor; result = Reflect.construct(Super, arguments, NewTarget); } else { result = Super.apply(this, arguments); } return _possibleConstructorReturn(this, result); }; }

function _possibleConstructorReturn(self, call) { if (call && (_typeof(call) === "object" || typeof call === "function")) { return call; } else if (call !== void 0) { throw new TypeError("Derived constructors may only return object or undefined"); } return _assertThisInitialized(self); }

function _assertThisInitialized(self) { if (self === void 0) { throw new ReferenceError("this hasn't been initialised - super() hasn't been called"); } return self; }

function _isNativeReflectConstruct() { if (typeof Reflect === "undefined" || !Reflect.construct) return false; if (Reflect.construct.sham) return false; if (typeof Proxy === "function") return true; try { Boolean.prototype.valueOf.call(Reflect.construct(Boolean, [], function () {})); return true; } catch (e) { return false; } }

function _getPrototypeOf(o) { _getPrototypeOf = Object.setPrototypeOf ? Object.getPrototypeOf : function _getPrototypeOf(o) { return o.__proto__ || Object.getPrototypeOf(o); }; return _getPrototypeOf(o); }

function _defineProperty(obj, key, value) { if (key in obj) { Object.defineProperty(obj, key, { value: value, enumerable: true, configurable: true, writable: true }); } else { obj[key] = value; } return obj; }

// =====================================================================================================================
//  D E C L A R A T I O N S
// =====================================================================================================================
var classes = (0, _stylize["default"])('StyleEditor', {
  root: {
    fontFamily: 'Consolas, Liberation Mono, Menlo, monospace',
    // GitHub
    fontSize: '12px',
    // Chrome
    textAlign: 'left',
    overflow: 'auto',
    color: 'black',
    position: 'relative',
    cursor: 'default',
    boxSizing: 'border-box',
    border: 'solid 1px silver',
    padding: 4,
    '& *': {
      boxSizing: 'border-box'
    }
  },
  isEmpty: {
    minHeight: 20,
    cursor: 'text',
    background: '#eee',
    '&:hover': {
      background: '#ddd'
    }
  },
  isLocked: {
    '& *': {
      pointerEvents: 'none'
    }
  },
  scopeBar: {
    display: 'flex',
    alignItems: 'center',
    gap: 6,
    marginBottom: 6,
    paddingBottom: 6,
    borderBottom: '1px solid silver',
    flexWrap: 'wrap'
  },
  viewButton: {
    font: 'inherit',
    fontSize: '12px',
    padding: '2px 10px',
    border: 'solid 1px #bbb',
    background: '#f6f6f6',
    color: 'black',
    cursor: 'pointer',
    borderRadius: 3
  },
  viewButtonActive: {
    background: 'rgb(0, 116, 232)',
    borderColor: 'rgb(0, 116, 232)',
    color: 'white'
  },
  scopeBarHint: {
    color: '#888',
    fontSize: '11px'
  }
});
var hasControlledWarning = false; // =====================================================================================================================
//  C O M P O N E N T
// =====================================================================================================================

var StyleEditor = /*#__PURE__*/function (_React$Component) {
  _inherits(StyleEditor, _React$Component);

  var _super = _createSuper(StyleEditor);

  // Private variables:
  // a simulation of `memoize-one`
  // a simulation of `memoize-one`

  /**
   *
   */
  function StyleEditor(props) {
    var _this;

    _classCallCheck(this, StyleEditor);

    _this = _super.call(this, props);

    _defineProperty(_assertThisInitialized(_this), "currentRules", []);

    _defineProperty(_assertThisInitialized(_this), "memoRules", _this.currentRules);

    _defineProperty(_assertThisInitialized(_this), "memoCSS", '');

    _defineProperty(_assertThisInitialized(_this), "isControlled", false);

    _defineProperty(_assertThisInitialized(_this), "computeRules", function (css) {
      if (_this.memoCSS === css) {
        return _this.memoRules;
      }

      var rules = (0, _analyze["default"])(css);
      _this.memoCSS = css;
      _this.memoRules = rules;
      return rules;
    });

    _defineProperty(_assertThisInitialized(_this), "onEditBegin", function () {
      _this.setState({
        isEditing: true
      });
    });

    _defineProperty(_assertThisInitialized(_this), "onEditChange", function (id, payload) {
      var onChange = _this.props.onChange;

      if (onChange) {
        var freshBlob = computeBlobFromPayload(_this.currentRules, id, payload);

        _this.emittedCss = freshBlob;

        _this.announceOnChange(freshBlob);
      }
    });

    _defineProperty(_assertThisInitialized(_this), "announceOnChange", function (rulesOrBlob) {
      var _this$props = _this.props,
          onChange = _this$props.onChange,
          outputFormats = _this$props.outputFormats;

      if (onChange) {
        var rules = typeof rulesOrBlob === 'string' ? null : rulesOrBlob; // null means lazy initialization

        var formats = outputFormats.replace(/\s/g, '').split(',');
        var output = [];

        var _iterator = _createForOfIteratorHelper(formats),
            _step;

        try {
          for (_iterator.s(); !(_step = _iterator.n()).done;) {
            var format = _step.value;

            switch (format) {
              case 'preserved':
                if (rules) {
                  output.push((0, _stringify["default"])(rulesOrBlob));
                } else {
                  output.push(rulesOrBlob);
                }

                break;

              case 'machine':
                if (!rules) {
                  rules = _this.computeRules(rulesOrBlob);
                }

                output.push(JSON.parse(JSON.stringify(rules))); // TODO: use something faster

                break;

              case 'pretty':
              default:
                if (!rules) {
                  rules = _this.computeRules(rulesOrBlob);
                }

                output.push((0, _prettify["default"])(rules));
                break;
            }
          }
        } catch (err) {
          _iterator.e(err);
        } finally {
          _iterator.f();
        }

        onChange(output.length > 1 ? output : output[0] || '');
      }
    });

    _defineProperty(_assertThisInitialized(_this), "onEditEnd", function (id, payload) {
      if (_this.isControlled) {
        _this.setState({
          isEditing: false
        }); // there's no need to do anything else. Our parent already has the payload from the onChange event

      } else {
        // uncontrolled
        var endBlob = computeBlobFromPayload(_this.currentRules, id, payload);
        _this.emittedCss = endBlob;

        _this.setState({
          isEditing: false,
          internalValue: endBlob
        });
      }
    });

    _defineProperty(_assertThisInitialized(_this), "onTick", function (id, desiredTick) {
      var freshBlob = desiredTick ? (0, _unignore["default"])(_this.currentRules, id) : (0, _ignore["default"])(_this.currentRules, id);

      _this.emittedCss = freshBlob;

      _this.announceOnChange(freshBlob);

      if (!_this.isControlled) {
        _this.setState({
          internalValue: freshBlob
        });
      }
    });

    _defineProperty(_assertThisInitialized(_this), "onCopy", function (event) {
      if ((0, _hasSelection["default"])()) return;
      var blob = (0, _prettify["default"])(_this.currentRules);
      event.nativeEvent.clipboardData.setData('text/plain', blob);
      event.preventDefault();
    });

    _defineProperty(_assertThisInitialized(_this), "onClick", function () {
      if ((0, _hasSelection["default"])()) return;

      _this.setState({
        isEditing: true,
        hasArea: true
      });
    });

    _defineProperty(_assertThisInitialized(_this), "onAreaChange", function (id, payload) {
      var onChange = _this.props.onChange;

      if (onChange) {
        _this.announceOnChange(payload.selector);
      }
    });

    _defineProperty(_assertThisInitialized(_this), "onAreaBlur", function (id, payload) {
      if (_this.isControlled) {
        _this.setState({
          isEditing: false,
          hasArea: false
        }); // there's no need to do anything else. Our parent already has the payload from the onChange event

      } else {
        // uncontrolled
        _this.setState({
          isEditing: false,
          hasArea: false,
          internalValue: payload.selector
        });
      }
    });

    // -----------------------------------------------------------------------------------------------------------------
    // S C O P E D   M E D I A - C O N T E X T   O V E R R I D E S
    //
    // The ledger keeps the editor-owned rule(s) per context+selector alive across
    // controlled value echoes. A source string that is not our own last commit is
    // treated as new author input and the ledger is cleared during render.
    // -----------------------------------------------------------------------------------------------------------------

    _defineProperty(_assertThisInitialized(_this), "scopeLedger", new Map());

    _defineProperty(_assertThisInitialized(_this), "emittedCss", null);

    _defineProperty(_assertThisInitialized(_this), "onSwitchViewTree", function () {
      _this.setState({
        view: 'tree'
      });
    });

    _defineProperty(_assertThisInitialized(_this), "onSwitchViewScope", function () {
      _this.setState({
        view: 'scope'
      });
    });

    _defineProperty(_assertThisInitialized(_this), "onScopeSelectPath", function (path) {
      _this.setState({
        scopedPath: path
      });
    });

    _defineProperty(_assertThisInitialized(_this), "scopeContext", function () {
      var scopeProp = _this.props.scope || {};
      var path = _this.state.scopedPath || _scoped.scopePath(scopeProp) || [];
      var selector = scopeProp.selector;
      return {
        scopeProp: scopeProp,
        path: path,
        selector: selector,
        ctxKey: _scoped.scopeContextKey(path, selector)
      };
    });

    _defineProperty(_assertThisInitialized(_this), "scopeCommit", function (result, ctxKey, ledgerEntry) {
      if (!result || !result.ok) {
        return false;
      }

      _this.emittedCss = result.css;

      if (ledgerEntry) {
        _this.scopeLedger.set(ctxKey, ledgerEntry);
      } else {
        _this.scopeLedger.delete(ctxKey);
      }

      // Reuse the exact output pipeline as rule-tree edits: preserved is the
      // edited source; machine/pretty are generated from the same result.
      _this.announceOnChange(result.css);

      if (!_this.isControlled) {
        _this.setState({
          internalValue: result.css
        });
      }

      return true;
    });

    _defineProperty(_assertThisInitialized(_this), "onScopeCreate", function (row) {
      var ctx = _this.scopeContext();
      var ledgerEntry = _this.scopeLedger.get(ctx.ctxKey) || null;
      var entry = {
        key: row.key,
        name: row.name,
        value: row.effective.value,
        important: !!row.effective.important
      };
      var result = _scoped.applyScopeUpsert(_this.currentSource, _scoped.scopeDescriptor(ctx.selector, ctx.path), entry, ledgerEntry ? ledgerEntry.decls : null);

      _this.scopeCommit(result, ctx.ctxKey, result.ok ? {
        path: ctx.path,
        selector: ctx.selector,
        decls: result.decls
      } : null);
    });

    _defineProperty(_assertThisInitialized(_this), "onScopeUpsert", function (key, patch) {
      var ctx = _this.scopeContext();
      var ledgerEntry = _this.scopeLedger.get(ctx.ctxKey);
      var current = null;

      if (ledgerEntry && ledgerEntry.decls) {
        for (var i = 0; i < ledgerEntry.decls.length; i++) {
          if (ledgerEntry.decls[i].key === key) {
            current = ledgerEntry.decls[i];
            break;
          }
        }
      }

      var entry = {
        key: key,
        name: current ? current.name : key,
        value: patch.value != null ? patch.value : current ? current.value : '',
        important: patch.important != null ? !!patch.important : current ? !!current.important : false
      };
      var result = _scoped.applyScopeUpsert(_this.currentSource, _scoped.scopeDescriptor(ctx.selector, ctx.path), entry, ledgerEntry ? ledgerEntry.decls : null);

      _this.scopeCommit(result, ctx.ctxKey, result.ok ? {
        path: ctx.path,
        selector: ctx.selector,
        decls: result.decls
      } : null);
    });

    _defineProperty(_assertThisInitialized(_this), "onScopeRemove", function (key) {
      var ctx = _this.scopeContext();
      var ledgerEntry = _this.scopeLedger.get(ctx.ctxKey) || null;
      var result = _scoped.applyScopeRemove(_this.currentSource, _scoped.scopeDescriptor(ctx.selector, ctx.path), key, ledgerEntry ? ledgerEntry.decls : null);

      if (!result.ok) {
        _this.scopeCommit(result, ctx.ctxKey, null);
        return;
      }

      if (result.decls && result.decls.length) {
        _this.scopeCommit(result, ctx.ctxKey, {
          path: ctx.path,
          selector: ctx.selector,
          decls: result.decls
        });
      } else {
        // Last override withdrawn: the editor rule and its newlines are gone,
        // so there is no ledger entry left to own.
        _this.scopeLedger.delete(ctx.ctxKey);
        _this.emittedCss = result.css;

        _this.announceOnChange(result.css);

        if (!_this.isControlled) {
          _this.setState({
            internalValue: result.css
          });
        }
      }
    });

    _defineProperty(_assertThisInitialized(_this), "onScopeAdd", function (entry) {
      var ctx = _this.scopeContext();
      var ledgerEntry = _this.scopeLedger.get(ctx.ctxKey) || null;
      var key = _scoped.propertyKey(entry.name);
      var result = _scoped.applyScopeUpsert(_this.currentSource, _scoped.scopeDescriptor(ctx.selector, ctx.path), {
        key: key,
        name: entry.name,
        value: entry.value,
        important: !!entry.important
      }, ledgerEntry ? ledgerEntry.decls : null);

      _this.scopeCommit(result, ctx.ctxKey, result.ok ? {
        path: ctx.path,
        selector: ctx.selector,
        decls: result.decls
      } : null);
    });

    (0, _stylize.prepareStyling)();
    var initialScopePath = _scoped.scopePath(props.scope);
    _this.state = {
      isEditing: false,
      hasArea: false,
      internalValue: props.defaultValue,
      view: props.scope ? 'scope' : 'tree',
      scopedPath: initialScopePath || []
    };
    return _this;
  }
  /**
   *
   */


  _createClass(StyleEditor, [{
    key: "render",
    value: function render() {
      var _this$props2 = this.props,
          value = _this$props2.value,
          className = _this$props2.className,
          readOnly = _this$props2.readOnly,
          scopeProp = _this$props2.scope,
          other = _objectWithoutProperties(_this$props2, _excluded);

      var _this$state = this.state,
          isEditing = _this$state.isEditing,
          hasArea = _this$state.hasArea,
          internalValue = _this$state.internalValue,
          view = _this$state.view,
          scopedPathState = _this$state.scopedPath;
      delete other.outputFormats; // not used in render

      var hasScope = !!scopeProp;
      this.isControlled = checkIsControlled(this.props);
      var usedValue = this.isControlled ? value : internalValue;
      this.currentRules = typeof usedValue === 'string' ? this.computeRules(usedValue) : usedValue;
      this.currentSource = typeof usedValue === 'string' ? usedValue : (0, _stringify["default"])(this.currentRules);
      var isEmpty = !this.currentRules.length;

      // A source string that is not the result of our own last commit is new
      // author input (e.g. an external controlled value): clear the editor
      // ownership ledger and re-locate the context from the new text.
      if (hasScope && this.emittedCss != null && this.currentSource !== this.emittedCss && this.scopeLedger.size) {
        this.scopeLedger = new Map();
      }

      var scopedPath = scopedPathState || _scoped.scopePath(scopeProp) || [];
      var scopeModel = null;
      var scopeLedgerEntry = null;

      if (hasScope) {
        var scopeCtxKey = _scoped.scopeContextKey(scopedPath, scopeProp.selector);
        scopeLedgerEntry = this.scopeLedger.get(scopeCtxKey) || null;
        var ownedKeys = scopeLedgerEntry ? scopeLedgerEntry.decls.map(function (d) {
          return d.key;
        }) : null;
        scopeModel = (0, _scoped.buildScopeModel)(this.currentRules, _scoped.scopeDescriptor(scopeProp.selector, scopedPath), ownedKeys);
      }

      var children = [];

      if (hasScope) {
        children.push( /*#__PURE__*/_react["default"].createElement("div", {
          key: 'scope-bar',
          className: classes.scopeBar,
          "data-testid": "scope-toolbar"
        }, /*#__PURE__*/_react["default"].createElement("button", {
          type: "button",
          key: 'view-tree',
          "data-testid": "view-tree",
          className: (0, _cls["default"])(classes.viewButton, view === 'tree' && classes.viewButtonActive),
          onClick: this.onSwitchViewTree
        }, '规则树'), /*#__PURE__*/_react["default"].createElement("button", {
          type: "button",
          key: 'view-scope',
          "data-testid": "view-scope",
          className: (0, _cls["default"])(classes.viewButton, view === 'scope' && classes.viewButtonActive),
          onClick: this.onSwitchViewScope
        }, '上下文覆盖'), /*#__PURE__*/_react["default"].createElement("span", {
          key: 'scope-hint',
          className: classes.scopeBarHint
        }, 'scope ' + String(scopeProp.selector) + ' · path [' + scopedPath.join(',') + ']')));
      }

      if (!isEmpty && (!hasScope || view === 'tree')) {
        children.push( /*#__PURE__*/_react["default"].createElement(_Rule["default"], {
          key: 'rule-tree',
          selector: 'root',
          kids: this.currentRules,
          isTop: true,
          onEditBegin: this.onEditBegin,
          onEditChange: this.onEditChange,
          onEditEnd: this.onEditEnd,
          onTick: this.onTick
        }));
      }

      if (hasArea) {
        children.push( /*#__PURE__*/_react["default"].createElement(_Area["default"], {
          key: 'area',
          id: null,
          defaultValue: '',
          payloadProperty: 'selector',
          onChange: this.onAreaChange,
          onBlur: this.onAreaBlur
        }));
      }

      if (hasScope && view === 'scope') {
        children.push( /*#__PURE__*/_react["default"].createElement(_ScopedView["default"], {
          key: 'scoped-view',
          model: scopeModel,
          ledgerEntry: scopeLedgerEntry,
          onSelectPath: this.onScopeSelectPath,
          onCreate: this.onScopeCreate,
          onUpsert: this.onScopeUpsert,
          onRemove: this.onScopeRemove,
          onAdd: this.onScopeAdd
        }));
      }

      return /*#__PURE__*/_react["default"].createElement("div", _extends({
        onCopy: this.onCopy,
        onClick: isEmpty ? this.onClick : null
      }, other, {
        className: (0, _cls["default"])(classes.root, isEmpty && !hasArea && classes.isEmpty, (isEditing || readOnly) && classes.isLocked, className)
      }), children);
    }
    /**
     *
     */
    // componentDidMount() {
    //     this.announceOnChange(this.currentRules);
    // }

    /**
     * Under no circumstances do we allow updates while an edit is on-going.
     * Alas, because of this small restriction, we had to quit using PureComponent and had to duplicate its
     * functionality by manually checking if values have actually changed.
     */

  }, {
    key: "shouldComponentUpdate",
    value: function shouldComponentUpdate(nextProps, nextState, nextContext) {
      if (this.state.isEditing) {
        return nextState.isEditing === false; // allow updates only in order to exit editing mode
      }

      for (var key in nextProps) {
        if (this.props[key] !== nextProps[key]) {
          if (key !== 'defaultValue') {
            // we're ignoring changes to defaultValue
            return true;
          }
        }
      }

      for (var _key in nextState) {
        if (this.state[_key] !== nextState[_key]) {
          return true;
        }
      }

      return false;
    }
    /**
     * External `scope` prop changes (a parent driving the branch) re-locate the
     * selected media path. In-panel branch clicks only update internal state and
     * never touch this prop comparison.
     */

  }, {
    key: "componentDidUpdate",
    value: function componentDidUpdate(prevProps) {
      if (this.props.scope === prevProps.scope) return;
      var prevKey = JSON.stringify(prevProps.scope || null);
      var nextKey = JSON.stringify(this.props.scope || null);
      if (prevKey === nextKey) return;
      var nextPath = _scoped.scopePath(this.props.scope);
      this.setState({
        scopedPath: nextPath || []
      });
    }
    /**
     *
     */

  }, {
    key: "componentWillUnmount",
    value: function componentWillUnmount() {
      (0, _stylize.releaseStyling)();
    }
    /**
     *
     */

  }]);

  return StyleEditor;
}(_react["default"].Component); // =====================================================================================================================
//  H E L P E R S
// =====================================================================================================================

/**
 *
 */


var checkIsControlled = function checkIsControlled(props) {
  if (props.value !== undefined) {
    if (!props.onChange && !props.readOnly && !hasControlledWarning) {
      hasControlledWarning = true;

      if (window.console && window.console.warn) {
        console.warn('You provided a `value` prop to StyleEditor without an `onChange` handler. ' + 'This will render a read-only field. If the StyleEditor should be mutable, use `defaultValue`. ' + 'Otherwise, set either `onChange` or `readOnly`.');
      }
    }

    return true;
  } else {
    return false;
  }
};
/**
 *
 */


var computeBlobFromPayload = function computeBlobFromPayload(rules, id, payload) {
  // Without deep-cloning, writing inside #foo{} produces: #foo{c;} #foo{co;c;} #foo{col;co;c;} etc.
  // TODO: find a better way
  var rulesDeepClone = JSON.parse(JSON.stringify(rules));

  var _modify = (0, _modify2["default"])(rulesDeepClone, id, payload),
      freshRules = _modify.freshRules,
      freshNode = _modify.freshNode,
      parentNode = _modify.parentNode;

  if (payload[_COMMON.AFTER_BEGIN]) {
    // can only be dispatched by AT/RULE
    var node = createTemporaryDeclaration(payload[_COMMON.AFTER_BEGIN]);
    freshNode.kids.unshift(node);
  } else if (payload[_COMMON.BEFORE]) {
    // can only be dispatched by AT/RULE and can only create AT/RULE
    var _node = createTemporaryRule(payload[_COMMON.BEFORE]);

    var siblings = parentNode.kids;
    var index = siblings.findIndex(function (item) {
      return item.id === id;
    });
    siblings.splice(index, 0, _node);
  } else if (payload[_COMMON.AFTER]) {
    // can be dispatched by any type of node
    var text = payload[_COMMON.AFTER];

    var _node2;

    switch (freshNode.type // freshNode is in fact the anchor node, NOT the node we're about to create
    ) {
      case _COMMON.ATRULE:
        if (freshNode.hasBraceBegin && !freshNode.hasBraceEnd) {
          text = '}' + text;
        } else if (!freshNode.hasSemicolon) {
          text = ';' + text;
        }

        _node2 = createTemporaryRule(text);
        break;

      case _COMMON.RULE:
        if (!freshNode.hasBraceEnd) {
          text = '}' + text;
        }

        _node2 = createTemporaryRule(text);
        break;

      case _COMMON.DECLARATION:
        if (!freshNode.hasSemicolon) {
          text = ';' + text;
        }

        _node2 = createTemporaryDeclaration(text);
        break;

      case _COMMON.COMMENT:
        if (!freshNode.hasSlashEnd) {
          text = '*/' + text;
        }

        if (parentNode.type === _COMMON.ATRULE) {
          _node2 = createTemporaryRule(text);
        } else {
          _node2 = createTemporaryDeclaration(text);
        }

        break;

      default: // nothing

    }

    var _siblings = parentNode.kids;

    var _index = _siblings.findIndex(function (item) {
      return item.id === id;
    });

    _siblings.splice(_index + 1, 0, _node2);
  } else if (payload.value) {
    freshNode.hasColon = true;
  }

  return (0, _stringify["default"])(freshRules);
};
/**
 *
 */


var createTemporaryDeclaration = function createTemporaryDeclaration(text) {
  if (!text.match(/;\s*$/)) {
    // doesn't end with semicolon
    text += ';'; // close it
  }

  return {
    type: _COMMON.DECLARATION,
    property: text,
    value: ''
  };
};
/**
 *
 */


var createTemporaryRule = function createTemporaryRule(text) {
  if (text.match(/^\s*@/)) {
    // ATRULE
    if (!text.match(/[{};]/)) {
      // doesn't contain braces or semicolons
      text += ';'; // close it. We assume this is not a nested ATRULE
    }
  } else {
    // RULE
    if (!text.match(/[{}]/)) {
      // doesn't contain braces
      text += '{}'; // close it
    }
  }

  return {
    type: _COMMON.RULE,
    selector: text
  };
}; // =====================================================================================================================
//  D E F I N I T I O N
// =====================================================================================================================


StyleEditor.defaultProps = {
  outputFormats: 'pretty',
  onChange: null,
  defaultValue: '',
  value: undefined,
  readOnly: false
};
var _default = StyleEditor;
exports["default"] = _default;
},
"lib/index.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
Object.defineProperty(exports, "analyze", {
  enumerable: true,
  get: function get() {
    return _analyze["default"];
  }
});
exports["default"] = void 0;
Object.defineProperty(exports, "parse", {
  enumerable: true,
  get: function get() {
    return _parse["default"];
  }
});
Object.defineProperty(exports, "prettify", {
  enumerable: true,
  get: function get() {
    return _prettify["default"];
  }
});
Object.defineProperty(exports, "stringify", {
  enumerable: true,
  get: function get() {
    return _stringify["default"];
  }
});
Object.defineProperty(exports, "scoped", {
  enumerable: true,
  get: function get() {
    return _scoped;
  }
});

var _StyleEditor = _interopRequireDefault(require("./components/StyleEditor"));

var _analyze = _interopRequireDefault(require("./utils/analyze"));

var _parse = _interopRequireDefault(require("./utils/parse"));

var _stringify = _interopRequireDefault(require("./utils/stringify"));

var _prettify = _interopRequireDefault(require("./utils/prettify"));

var _scoped = require("./utils/scoped");

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

var _default = _StyleEditor["default"];
exports["default"] = _default;
},
"lib/utils/COMMON.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports.SLASH_SUBSTITUTE = exports.RULE = exports.DECLARATION = exports.COMMENT = exports.BEFORE = exports.ATRULE = exports.AFTER_BEGIN = exports.AFTER = void 0;
var RULE = 'rule';
exports.RULE = RULE;
var ATRULE = 'atrule';
exports.ATRULE = ATRULE;
var DECLARATION = 'declaration';
exports.DECLARATION = DECLARATION;
var COMMENT = 'comment';
exports.COMMENT = COMMENT;
var SLASH_SUBSTITUTE = '!';
exports.SLASH_SUBSTITUTE = SLASH_SUBSTITUTE;
var AFTER_BEGIN = 'afterBegin';
exports.AFTER_BEGIN = AFTER_BEGIN;
var BEFORE = 'before';
exports.BEFORE = BEFORE;
var AFTER = 'after';
exports.AFTER = AFTER;
},
"lib/utils/analyze.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _parse = _interopRequireDefault(require("./parse.js"));

var _validate = _interopRequireDefault(require("./validate.js"));

var _identify = _interopRequireDefault(require("./identify.js"));

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

/**
 *
 */
var analyze = function analyze(css) {
  var rules = (0, _parse["default"])(css);
  (0, _validate["default"])(rules);
  (0, _identify["default"])(rules);
  return rules;
};

var _default = analyze;
exports["default"] = _default;
},
"lib/utils/clean.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var clean = function clean(blob) {
  return blob.trim().replace(/\s+/g, ' ');
};

var _default = clean;
exports["default"] = _default;
},
"lib/utils/cls.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

/*
A tiny alternative to `classnames`, `clsx` and `obj-str`.
*/
var cls = function cls() {
  var o = [];

  for (var _len = arguments.length, args = new Array(_len), _key = 0; _key < _len; _key++) {
    args[_key] = arguments[_key];
  }

  for (var _i = 0, _args = args; _i < _args.length; _i++) {
    var k = _args[_i];
    k && o.push(k);
  }

  return o.join(' ') || null;
};

var _default = cls;
exports["default"] = _default;
},
"lib/utils/hasSelection.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

/**
 *
 */
var hasSelection = function hasSelection() {
  return !window.getSelection().isCollapsed;
};

var _default = hasSelection;
exports["default"] = _default;
},
"lib/utils/identify.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _COMMON = require("./COMMON.js");

function _createForOfIteratorHelper(o, allowArrayLike) { var it = typeof Symbol !== "undefined" && o[Symbol.iterator] || o["@@iterator"]; if (!it) { if (Array.isArray(o) || (it = _unsupportedIterableToArray(o)) || allowArrayLike && o && typeof o.length === "number") { if (it) o = it; var i = 0; var F = function F() {}; return { s: F, n: function n() { if (i >= o.length) return { done: true }; return { done: false, value: o[i++] }; }, e: function e(_e) { throw _e; }, f: F }; } throw new TypeError("Invalid attempt to iterate non-iterable instance.\nIn order to be iterable, non-array objects must have a [Symbol.iterator]() method."); } var normalCompletion = true, didErr = false, err; return { s: function s() { it = it.call(o); }, n: function n() { var step = it.next(); normalCompletion = step.done; return step; }, e: function e(_e2) { didErr = true; err = _e2; }, f: function f() { try { if (!normalCompletion && it["return"] != null) it["return"](); } finally { if (didErr) throw err; } } }; }

function _unsupportedIterableToArray(o, minLen) { if (!o) return; if (typeof o === "string") return _arrayLikeToArray(o, minLen); var n = Object.prototype.toString.call(o).slice(8, -1); if (n === "Object" && o.constructor) n = o.constructor.name; if (n === "Map" || n === "Set") return Array.from(o); if (n === "Arguments" || /^(?:Ui|I)nt(?:8|16|32)(?:Clamped)?Array$/.test(n)) return _arrayLikeToArray(o, minLen); }

function _arrayLikeToArray(arr, len) { if (len == null || len > arr.length) len = arr.length; for (var i = 0, arr2 = new Array(len); i < len; i++) { arr2[i] = arr[i]; } return arr2; }

var MAX_CHARS = 32; // how many characters to use as identifier. Protects against giant base64.

/**
 *
 */

var identify = function identify(list) {
  var usedIds = arguments.length > 1 && arguments[1] !== undefined ? arguments[1] : {};

  var _iterator = _createForOfIteratorHelper(list),
      _step;

  try {
    for (_iterator.s(); !(_step = _iterator.n()).done;) {
      var item = _step.value;
      var id = void 0;

      switch (item.type) {
        case _COMMON.ATRULE:
        case _COMMON.RULE:
          id = item.selector.trim() + (item.hasBraceBegin ? '{' : '') + (item.hasSemicolon ? ';' : '');
          break;

        case _COMMON.DECLARATION:
          id = item.property.trim() + (item.hasColon ? ':' : '') + item.value.substr(0, MAX_CHARS) + (item.hasSemicolon ? ';' : '');
          break;

        case _COMMON.COMMENT:
          id = '/*' + item.content.substr(0, MAX_CHARS) + '*/';
          break;

        default: // nothing

      }

      if (id in usedIds) {
        usedIds[id]++;
        item.id = id + usedIds[id];
      } else {
        usedIds[id] = 1;
        item.id = id;
      }

      if (item.kids && item.kids.length) {
        identify(item.kids, usedIds);
      }
    }
  } catch (err) {
    _iterator.e(err);
  } finally {
    _iterator.f();
  }
};

var _default = identify;
exports["default"] = _default;
},
"lib/utils/ignore.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _modify2 = _interopRequireDefault(require("./modify.js"));

var _stringify = _interopRequireDefault(require("./stringify.js"));

var _COMMON = require("./COMMON.js");

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _createForOfIteratorHelper(o, allowArrayLike) { var it = typeof Symbol !== "undefined" && o[Symbol.iterator] || o["@@iterator"]; if (!it) { if (Array.isArray(o) || (it = _unsupportedIterableToArray(o)) || allowArrayLike && o && typeof o.length === "number") { if (it) o = it; var i = 0; var F = function F() {}; return { s: F, n: function n() { if (i >= o.length) return { done: true }; return { done: false, value: o[i++] }; }, e: function e(_e) { throw _e; }, f: F }; } throw new TypeError("Invalid attempt to iterate non-iterable instance.\nIn order to be iterable, non-array objects must have a [Symbol.iterator]() method."); } var normalCompletion = true, didErr = false, err; return { s: function s() { it = it.call(o); }, n: function n() { var step = it.next(); normalCompletion = step.done; return step; }, e: function e(_e2) { didErr = true; err = _e2; }, f: function f() { try { if (!normalCompletion && it["return"] != null) it["return"](); } finally { if (didErr) throw err; } } }; }

function _unsupportedIterableToArray(o, minLen) { if (!o) return; if (typeof o === "string") return _arrayLikeToArray(o, minLen); var n = Object.prototype.toString.call(o).slice(8, -1); if (n === "Object" && o.constructor) n = o.constructor.name; if (n === "Map" || n === "Set") return Array.from(o); if (n === "Arguments" || /^(?:Ui|I)nt(?:8|16|32)(?:Clamped)?Array$/.test(n)) return _arrayLikeToArray(o, minLen); }

function _arrayLikeToArray(arr, len) { if (len == null || len > arr.length) len = arr.length; for (var i = 0, arr2 = new Array(len); i < len; i++) { arr2[i] = arr[i]; } return arr2; }

/**
 *
 */
var ignore = function ignore(oldRules, id) {
  var _modify = (0, _modify2["default"])(oldRules, id, {}),
      freshRules = _modify.freshRules,
      freshNode = _modify.freshNode; // blank change to get the `freshNode`


  var content = stringifyAndHandleComments([freshNode]);

  for (var key in freshNode) {
    delete freshNode[key];
  }

  Object.assign(freshNode, {
    type: _COMMON.COMMENT,
    prefix: '',
    hasSlashEnd: true,
    content: content
  });
  return (0, _stringify["default"])(freshRules);
};
/**
 *
 */


var stringifyAndHandleComments = function stringifyAndHandleComments(kids) {
  return flatten(kids).join('');
};
/**
 *
 */


var flatten = function flatten(kids) {
  var accumulator = arguments.length > 1 && arguments[1] !== undefined ? arguments[1] : [];

  var _iterator = _createForOfIteratorHelper(kids),
      _step;

  try {
    for (_iterator.s(); !(_step = _iterator.n()).done;) {
      var item = _step.value;

      switch (item.type) {
        case _COMMON.ATRULE:
        case _COMMON.RULE:
          accumulator.push(handleInlineComments(item.selector) + (item.hasBraceBegin ? '{' : ''));

          if (item.kids && item.kids.length) {
            flatten(item.kids, accumulator);
          }

          accumulator.push((item.hasBraceEnd ? '}' : '') + (item.hasSemicolon ? ';' : ''));
          break;

        case _COMMON.DECLARATION:
          accumulator.push(handleInlineComments(item.property) + (item.hasColon ? ':' : '') + handleInlineComments(item.value) + (item.hasSemicolon ? ';' : ''));
          break;

        case _COMMON.COMMENT:
          accumulator.push(item.prefix + _COMMON.SLASH_SUBSTITUTE + '*' + item.content + (item.hasSlashEnd ? '*' + _COMMON.SLASH_SUBSTITUTE : ''));
          break;

        default: // nothing

      }
    }
  } catch (err) {
    _iterator.e(err);
  } finally {
    _iterator.f();
  }

  return accumulator;
};
/**
 *
 */


var handleInlineComments = function handleInlineComments(blob) {
  return blob.split('/*').join(_COMMON.SLASH_SUBSTITUTE + '*').split('*/').join('*' + _COMMON.SLASH_SUBSTITUTE);
};

var _default = ignore;
exports["default"] = _default;
},
"lib/utils/modify.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

/*

*/

/**
 *
 */
var modify = function modify(nodeList, nodeId, payload) {
  var ancestors = findAncestors(nodeList, nodeId);
  var oldNode = ancestors.pop();
  var node = Object.assign({}, oldNode, payload);
  var originalNode = oldNode;
  var freshNode = node;

  for (var i = ancestors.length - 1; i >= 0; i--) {
    var oldParent = ancestors[i];
    var parent = ancestors[i] = Object.assign({}, oldParent);
    var kids = parent.kids = parent.kids.slice();
    var index = kids.indexOf(oldNode);
    kids[index] = node;
    oldNode = oldParent;
    node = parent;
  }

  return {
    freshRules: node.kids,
    originalNode: originalNode,
    freshNode: freshNode,
    parentNode: ancestors[ancestors.length - 1]
  };
};

var findAncestors = function findAncestors(nodeList, nodeId) {
  var path = [{
    kids: nodeList
  }];
  var indexes = [];
  var level = 0;
  var i = 0;
  var kids = nodeList;

  while (true) {
    var node = kids[i];

    if (!node) {
      level--;
      path.pop();

      if (level < 0) {
        break;
      }

      i = indexes[level] + 1;
      kids = path[level].kids;
    } else {
      if (node.id === nodeId) {
        path.push(node);
        return path;
      }

      if (node.kids) {
        path.push(node);
        indexes[level] = i;
        level++;
        i = 0;
        kids = node.kids;
      } else {
        i++;
      }
    }
  }

  return null;
};

var _default = modify;
exports["default"] = _default;
},
"lib/utils/parse.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _COMMON = require("./COMMON.js");

function _createForOfIteratorHelper(o, allowArrayLike) { var it = typeof Symbol !== "undefined" && o[Symbol.iterator] || o["@@iterator"]; if (!it) { if (Array.isArray(o) || (it = _unsupportedIterableToArray(o)) || allowArrayLike && o && typeof o.length === "number") { if (it) o = it; var i = 0; var F = function F() {}; return { s: F, n: function n() { if (i >= o.length) return { done: true }; return { done: false, value: o[i++] }; }, e: function e(_e) { throw _e; }, f: F }; } throw new TypeError("Invalid attempt to iterate non-iterable instance.\nIn order to be iterable, non-array objects must have a [Symbol.iterator]() method."); } var normalCompletion = true, didErr = false, err; return { s: function s() { it = it.call(o); }, n: function n() { var step = it.next(); normalCompletion = step.done; return step; }, e: function e(_e2) { didErr = true; err = _e2; }, f: function f() { try { if (!normalCompletion && it["return"] != null) it["return"](); } finally { if (didErr) throw err; } } }; }

function _unsupportedIterableToArray(o, minLen) { if (!o) return; if (typeof o === "string") return _arrayLikeToArray(o, minLen); var n = Object.prototype.toString.call(o).slice(8, -1); if (n === "Object" && o.constructor) n = o.constructor.name; if (n === "Map" || n === "Set") return Array.from(o); if (n === "Arguments" || /^(?:Ui|I)nt(?:8|16|32)(?:Clamped)?Array$/.test(n)) return _arrayLikeToArray(o, minLen); }

function _arrayLikeToArray(arr, len) { if (len == null || len > arr.length) len = arr.length; for (var i = 0, arr2 = new Array(len); i < len; i++) { arr2[i] = arr[i]; } return arr2; }

// Fences:
var BRACES = 'braces';
var BRACKETS = 'brackets';
var PARENTHESIS = 'parenthesis'; // The following at-rules are special because they only accept DECLARATIONS as kids (just like a RULE).
// Normally, we should have had a type for each of the 18 at-rules. However, to simplify things, we chose to convert
// the following 3 at-rules from ATRULE to RULE:

var SPECIAL_ATRULES = ['@page', '@font-face', '@viewport']; // Constants used for the base64 replacements.

var BASE64 = ';base64,';
var BASE64_TEMP = BASE64 + '0'; // Global variables (to avoid passing them back and forth):

var info; // state information. Mostly flags that track delimiters.

var model; // the current model

var ancestors; // the list of parents of the current model

var declarations; // the list of all declarations, to help base64 replacements

/**
 *
 */

var parse = function parse(blob) {
  if (!blob || typeof blob !== 'string') {
    return [];
  } // Initialize global variables:


  info = {};
  resetInfo();
  ancestors = [];
  declarations = []; // The whole stylesheet simulates the ruleset block of a dummy ATRULE:

  var root = model = {
    type: _COMMON.ATRULE,
    hasBraceBegin: true,
    // the stylesheet started without any `{` because this is a simulated ATRULE
    kids: [] // these kids will be the output of `parse()`

  }; // Local variables:

  var len = blob.length;
  var chunk = '';
  var hiddenBase64 = []; // The GIANT loop:

  for (var i = 0; i < len; i++) {
    var c = blob.charAt(i);

    switch (c) {
      case '{':
        // -------------------- B R A C E   B E G I N ----------------------------------------------------
        if (isTokenPrevented()) {
          addFence(BRACES);
          chunk += c;
        } else {
          switch (model.type) {
            case _COMMON.ATRULE:
              if (model.hasBraceBegin) {
                // we're inside the ATRULE's body
                addRule(); // model is now a RULE

                model.selector = chunk;
                model.hasBraceBegin = true;
                chunk = '';
              } else {
                // we're inside the ATRULE's selector
                model.selector = chunk;
                model.hasBraceBegin = true;
                chunk = '';
                attemptConversionToRule();
              }

              break;

            case _COMMON.RULE:
              if (model.hasBraceBegin) {
                // we're inside the RULE's body
                addDeclaration(); // although this is an invalid declaration, we still add it

                chunk += c;
                addFence(BRACES);
              } else {
                // we're inside the RULE's selector
                model.selector = chunk;
                model.hasBraceBegin = true;
                chunk = '';
              }

              break;

            case _COMMON.DECLARATION:
              addFence(BRACES);
              chunk += c;
              break;

            default:
              // COMMENT
              chunk += c;
          }
        }

        break;

      case '}':
        // -------------------- B R A C E   E N D --------------------------------------------------------
        if (isTokenPrevented()) {
          removeFence(BRACES);
          chunk += c;
        } else {
          switch (model.type) {
            case _COMMON.ATRULE:
              if (model === root) {
                // the root is special because it cannot be closed with a brace
                addRule(); // yes, although this is an ending, we're actually beginning a new RULE

                chunk += c; // the selector will contain this ending brace
              } else {
                // normal ATRULE
                if (model.hasBraceBegin) {
                  // root
                  if (chunk) {
                    addRule();
                    model.selector = chunk;
                    goBack();
                  }

                  model.hasBraceEnd = true;
                  goBack();
                  chunk = '';
                } else {
                  // we're still inside the atrule's selector
                  removeFence(BRACES);
                  chunk += c;
                }
              }

              break;

            case _COMMON.RULE:
              if (model.hasBraceBegin) {
                // inside the rule's block. About to get closed.
                if (chunk) {
                  addDeclaration();
                  model.property = chunk;
                  goBack();
                }

                model.hasBraceEnd = true;
                goBack();
                chunk = '';
              } else {
                // inside the rule's selector
                removeFence(BRACES);
                chunk += c;
              }

              break;

            case _COMMON.DECLARATION:
              if (model.hasColon) {
                model.value = chunk;
              } else {
                model.property = chunk;
              }

              goBack();
              model.hasBraceEnd = true;
              goBack();
              chunk = '';
              break;

            default:
              // DECLARATION, COMMENT
              chunk += c;
          }
        }

        break;

      case '[':
        // -------------------- B R A C K E T   B E G I N ------------------------------------------------
        chunk += c; // we're accepting this character no matter what

        handleNormalCharacter(); // maybe this character creates a new model

        addFence(BRACKETS);
        break;

      case ']':
        // -------------------- B R A C K E T   E N D ----------------------------------------------------
        chunk += c; // we're accepting this character no matter what

        handleNormalCharacter(); // maybe this character creates a new model

        removeFence(BRACKETS);
        break;

      case '(':
        // -------------------- P A R E N T H E S I S   B E G I N ----------------------------------------
        chunk += c; // we're accepting this character no matter what

        handleNormalCharacter(); // maybe this character creates a new model

        addFence(PARENTHESIS);
        break;

      case ')':
        // -------------------- P A R E N T H E S I S   E N D --------------------------------------------
        chunk += c; // we're accepting this character no matter what

        handleNormalCharacter(); // maybe this character creates a new model

        removeFence(PARENTHESIS);
        break;

      case "'":
        // -------------------- S I N G L E   Q U O T E S ------------------------------------------------
        chunk += c; // we're accepting this character no matter what

        if (!info.comment && !info.doubleQuotes) {
          // single quotes are allowed
          if (!info.singleQuotes) {
            // this is an opening
            handleNormalCharacter(); // maybe this character creates a new model

            info.singleQuotes = true; // must be after any potential new model because of `resetInfo`
          } else {
            // this is a closure
            info.singleQuotes = false;
          }
        }

        break;

      case '"':
        // -------------------- D O U B L E   Q U O T E S -------------------------------------------------
        chunk += c; // we're accepting this character no matter what

        if (!info.comment && !info.singleQuotes) {
          // double quotes are allowed
          if (!info.doubleQuotes) {
            // this is an opening
            handleNormalCharacter(); // maybe this character creates a new model

            info.doubleQuotes = true; // must be after any potential new model because of `resetInfo`
          } else {
            // this is a closure
            info.doubleQuotes = false;
          }
        }

        break;

      case '@':
        // -------------------- A T ----------------------------------------------------------------------
        if (isTokenPrevented()) {
          chunk += c;
        } else {
          switch (model.type) {
            case _COMMON.ATRULE:
              if (model.hasBraceBegin) {
                // inside the atrule's block
                addAtrule();
                chunk += c;
              } else {
                // inside the atrule's selector
                chunk += c;
              }

              break;

            case _COMMON.RULE:
              if (model.hasBraceBegin) {
                // inside the rule's block
                addDeclaration();
                chunk += c;
              } else {
                // inside the rule's selector
                chunk += c;
              }

              break;

            default:
              // DECLARATION, COMMENT
              chunk += c;
          }
        }

        break;

      case ';':
        // -------------------- S E M I C O L O N --------------------------------------------------------
        if (isTokenPrevented()) {
          if (blob.substr(i, 8) === BASE64) {
            var base64EndingIndex = blob.indexOf(')', i + 8) - 1;
            var base64EndingChar = blob.charAt(base64EndingIndex);

            if (base64EndingChar === '"' || base64EndingChar === "'") {
              base64EndingIndex--;
            }

            hiddenBase64.push(blob.substring(i, base64EndingIndex + 1));
            i += base64EndingIndex - i;
            chunk += BASE64_TEMP;
          } else {
            chunk += c;
          }
        } else {
          switch (model.type) {
            case _COMMON.ATRULE:
              if (model.hasBraceBegin) {
                addRule();
                chunk += c;
              } else {
                // we're still inside the atrule's selector
                model.selector = chunk;
                model.hasSemicolon = true; // the current ATRULE has ended

                goBack();
                chunk = '';
              }

              break;

            case _COMMON.RULE:
              if (model.hasBraceBegin) {
                addDeclaration();
                model.property = chunk;
                model.hasSemicolon = true; // the newly created DECLARATION has ended

                goBack(); // model is again a RULE

                chunk = '';
              } else {
                // we're still inside the rule's selector
                chunk += c;
              }

              break;

            case _COMMON.DECLARATION:
              if (model.hasColon) {
                model.value = chunk;
              } else {
                model.property = chunk;
              }

              model.hasSemicolon = true;
              goBack();
              chunk = '';
              break;

            default:
              // COMMENT
              chunk += c;
          }
        }

        break;

      case ':':
        // -------------------- C O L O N ----------------------------------------------------------------
        if (isTokenPrevented()) {
          chunk += c;
        } else {
          switch (model.type) {
            case _COMMON.ATRULE:
              if (model.hasBraceBegin) {
                addRule();
              }

              chunk += c;
              break;

            case _COMMON.RULE:
              if (model.hasBraceBegin) {
                addDeclaration();
                model.property = chunk;
                model.hasColon = true;
                chunk = '';
              } else {
                // we're still inside the rule's selector
                chunk += c;
              }

              break;

            case _COMMON.DECLARATION:
              if (model.hasColon) {
                chunk += c;
              } else {
                model.property = chunk;
                chunk = '';
                model.hasColon = true;
              }

              break;

            default:
              // COMMENT
              chunk += c;
          }
        }

        break;

      case '\\':
        // -------------------- B A C K S L A S H -------------------------------------------------------
        i++;
        chunk += c + blob.charAt(i);
        handleNormalCharacter();
        break;

      case ' ': // -------------------- W H I T E S P A C E ------------------------------------------------------

      case '\r':
      case '\n':
      case '\t':
        chunk += c;
        break;

      case '/':
        // -------------------- S L A S H ----------------------------------------------------------------
        if (info.singleQuotes || info.doubleQuotes) {
          // cannot comment inside quotes
          chunk += c;
          handleNormalCharacter();
        } else if (!info.comment && blob.charAt(i + 1) === '*') {
          // a comment starts
          i++; // jump over the next star character

          if (model.hasBraceBegin) {
            // we're inside ATRULE/RULE, so this is a block comment
            addComment();
            model.prefix = chunk;
            chunk = '';
          } else {
            // inline comment
            chunk += '/*';
          }

          info.comment = true;
        } else if (info.comment && blob.charAt(i - 1) === '*') {
          // a comment ends
          if (model.type === _COMMON.COMMENT) {
            // block comment is ending
            model.content = chunk.slice(0, -1); // remove the already added star

            model.hasSlashEnd = true;
            goBack();
            chunk = '';
          } else {
            // inline comment is ending
            chunk += c;
            info.comment = false;
          }
        } else {
          chunk += c;
          handleNormalCharacter();
        }

        break;

      default:
        // -------------------- N O R M A L   C H A R A C T E R -------------------------------------------
        chunk += c;
        handleNormalCharacter();
    }
  }

  if (chunk) {
    // Decide what to do with the current chunk:
    switch (model.type) {
      case _COMMON.ATRULE:
        if (model.hasBraceBegin) {
          addRule();
          model.selector = chunk;
        } else {
          model.selector = chunk;
        }

        break;

      case _COMMON.RULE:
        if (model.hasBraceBegin) {
          addDeclaration();
          model.property = chunk;
        } else {
          model.selector = chunk;
        }

        break;

      case _COMMON.DECLARATION:
        if (model.hasColon) {
          model.value = chunk;
        } else {
          model.property = chunk;
        }

        break;

      case _COMMON.COMMENT:
        model.content = chunk;
        break;

      default: // nothing

    }
  } // Restore base64


  if (hiddenBase64.length) {
    restoreBase64(root.kids, hiddenBase64);
  } // Release global variables


  info = null;
  model = null;
  ancestors = null;
  declarations = null;
  return root.kids;
};
/**
 *
 */


var add = function add(freshModel) {
  model.kids.push(freshModel);
  ancestors.push(model);
  resetInfo();
  model = freshModel;
};
/**
 *
 */


var addAtrule = function addAtrule() {
  add({
    type: _COMMON.ATRULE,
    selector: '',
    hasSemicolon: false,
    hasBraceBegin: false,
    hasBraceEnd: false,
    kids: []
  });
};
/**
 *
 */


var addRule = function addRule() {
  add({
    type: _COMMON.RULE,
    selector: '',
    hasBraceBegin: false,
    hasBraceEnd: false,
    kids: []
  });
};
/**
 *
 */


var addDeclaration = function addDeclaration() {
  var declaration = {
    type: _COMMON.DECLARATION,
    property: '',
    hasColon: false,
    value: '',
    hasSemicolon: false
  };
  declarations.push(declaration);
  add(declaration);
};
/**
 *
 */


var addComment = function addComment() {
  add({
    type: _COMMON.COMMENT,
    prefix: '',
    hasSlashEnd: false,
    content: ''
  });
};
/**
 *
 */


var goBack = function goBack() {
  model = ancestors.pop(); // go back 1 level

  resetInfo();
};
/**
 *
 */


var attemptConversionToRule = function attemptConversionToRule() {
  var _iterator = _createForOfIteratorHelper(SPECIAL_ATRULES),
      _step;

  try {
    for (_iterator.s(); !(_step = _iterator.n()).done;) {
      var specialAtrule = _step.value;
      var trimmed = model.selector.trimLeft();

      if (trimmed.indexOf(specialAtrule) === 0) {
        model.type = _COMMON.RULE;
        delete model.hasSemicolon;
      }
    }
  } catch (err) {
    _iterator.e(err);
  } finally {
    _iterator.f();
  }
};
/**
 *
 */


var resetInfo = function resetInfo() {
  info.singleQuotes = false;
  info.doubleQuotes = false;
  info.comment = false;
  info.fences = [];
};
/**
 *
 */


var isTokenPrevented = function isTokenPrevented() {
  return Boolean(info.fences.length) || info.singleQuotes || info.doubleQuotes || info.comment;
};
/**
 *
 */


var addFence = function addFence(fenceType) {
  if (!(info.singleQuotes || info.doubleQuotes || info.comment)) {
    info.fences.push(fenceType);
  }
};
/**
 *
 */


var removeFence = function removeFence(fenceType) {
  if (info.fences[info.fences.length - 1] === fenceType) {
    info.fences.pop();
  }
};
/**
 *
 */


var handleNormalCharacter = function handleNormalCharacter() {
  if (model.hasBraceBegin) {
    if (model.type === _COMMON.RULE) {
      addDeclaration();
    } else if (model.type === _COMMON.ATRULE) {
      addRule();
    }
  }
};
/**
 *
 */


var restoreBase64 = function restoreBase64(list, hiddenBase64) {
  var _iterator2 = _createForOfIteratorHelper(list),
      _step2;

  try {
    for (_iterator2.s(); !(_step2 = _iterator2.n()).done;) {
      var item = _step2.value;

      switch (item.type) {
        case _COMMON.ATRULE:
        case _COMMON.RULE:
          if (item.kids && item.kids.length && hiddenBase64.length) {
            restoreBase64(item.kids, hiddenBase64);
          }

          break;

        case _COMMON.DECLARATION:
          item.value = item.value.replace(BASE64_TEMP, function () {
            return hiddenBase64.shift();
          });
          break;

        case _COMMON.COMMENT:
          item.content = item.content.replace(BASE64_TEMP, function () {
            return hiddenBase64.shift();
          });
          break;

        default: // nothing

      }
    }
  } catch (err) {
    _iterator2.e(err);
  } finally {
    _iterator2.f();
  }
};

var _default = parse;
exports["default"] = _default;
},
"lib/utils/prettify.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _COMMON = require("./COMMON");

var _clean = _interopRequireDefault(require("./clean"));

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _createForOfIteratorHelper(o, allowArrayLike) { var it = typeof Symbol !== "undefined" && o[Symbol.iterator] || o["@@iterator"]; if (!it) { if (Array.isArray(o) || (it = _unsupportedIterableToArray(o)) || allowArrayLike && o && typeof o.length === "number") { if (it) o = it; var i = 0; var F = function F() {}; return { s: F, n: function n() { if (i >= o.length) return { done: true }; return { done: false, value: o[i++] }; }, e: function e(_e) { throw _e; }, f: F }; } throw new TypeError("Invalid attempt to iterate non-iterable instance.\nIn order to be iterable, non-array objects must have a [Symbol.iterator]() method."); } var normalCompletion = true, didErr = false, err; return { s: function s() { it = it.call(o); }, n: function n() { var step = it.next(); normalCompletion = step.done; return step; }, e: function e(_e2) { didErr = true; err = _e2; }, f: function f() { try { if (!normalCompletion && it["return"] != null) it["return"](); } finally { if (didErr) throw err; } } }; }

function _unsupportedIterableToArray(o, minLen) { if (!o) return; if (typeof o === "string") return _arrayLikeToArray(o, minLen); var n = Object.prototype.toString.call(o).slice(8, -1); if (n === "Object" && o.constructor) n = o.constructor.name; if (n === "Map" || n === "Set") return Array.from(o); if (n === "Arguments" || /^(?:Ui|I)nt(?:8|16|32)(?:Clamped)?Array$/.test(n)) return _arrayLikeToArray(o, minLen); }

function _arrayLikeToArray(arr, len) { if (len == null || len > arr.length) len = arr.length; for (var i = 0, arr2 = new Array(len); i < len; i++) { arr2[i] = arr[i]; } return arr2; }

/**
 *
 */
var prettify = function prettify(kids) {
  return flatten(kids).join('');
};
/**
 *
 */


var flatten = function flatten(kids) {
  var accumulator = arguments.length > 1 && arguments[1] !== undefined ? arguments[1] : [];
  var indent = arguments.length > 2 && arguments[2] !== undefined ? arguments[2] : '';

  var _iterator = _createForOfIteratorHelper(kids),
      _step;

  try {
    for (_iterator.s(); !(_step = _iterator.n()).done;) {
      var item = _step.value;

      switch (item.type) {
        case _COMMON.ATRULE:
        case _COMMON.RULE:
          var type = item.type,
              _kids = item.kids,
              selector = item.selector,
              hasBraceBegin = item.hasBraceBegin,
              hasBraceEnd = item.hasBraceEnd,
              hasSemicolon = item.hasSemicolon;

          if (!_kids.length && !selector.trim() && !hasBraceBegin && !hasBraceEnd && !hasSemicolon) {
            continue;
          }

          accumulator.push(indent + (0, _clean["default"])(selector) + ' {\r\n');

          if (_kids && _kids.length) {
            flatten(_kids, accumulator, indent + '    ');
          }

          if (type === _COMMON.ATRULE && !hasBraceBegin) {
            accumulator.push(';\r\n');
          } else {
            accumulator.push(indent + '}\r\n');
          }

          break;

        case _COMMON.DECLARATION:
          if (!item.hasColon && !item.property.trim()) {
            continue;
          }

          accumulator.push(indent + (0, _clean["default"])(item.property) + ': ' + (0, _clean["default"])(item.value) + ';\r\n');
          break;

        case _COMMON.COMMENT:
          accumulator.push(indent + '/*' + item.content + '*/\r\n');
          break;

        default: // nothing

      }
    }
  } catch (err) {
    _iterator.e(err);
  } finally {
    _iterator.f();
  }

  return accumulator;
};

var _default = prettify;
exports["default"] = _default;
},
"lib/utils/scoped.js":function(require,module,exports){
"use strict";

/*
 * Scoped media-context editing for StyleEditor.
 *
 * A "scope" is a single selector (matched verbatim after trimming) plus a
 * mediaPath: the zero-based positions of complete-brace `@media` blocks among
 * the direct children of each container along the path. An empty path is the
 * whole stylesheet (the root container).
 *
 * This module is deliberately framework-free:
 *   - buildScopeModel() reads the parsed tree produced by the existing
 *     parse/identify/analyze pipeline and collects the declarations a context
 *     can inherit, merged with the task's !important-then-source-order rule.
 *   - the *apply* helpers perform precise, reversible text surgery for the
 *     single editor-owned rule per context+selector. They locate containers
 *     with a small brace scanner that respects strings and comments, so the
 *     rest of the author source (comments, CRLF, unknown at-rules, strings)
 *     is never re-serialized through the tree.
 */

var COMMON = require('./COMMON');

// ---------------------------------------------------------------------------------------------------------------------
// Property keys
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Canonical key for a declaration property. Ordinary CSS property names are
 * compared ASCII case-insensitively; `--` custom properties keep their case.
 */
function propertyKey(property) {
  var name = String(property == null ? '' : property).trim();
  if (name.slice(0, 2) === '--') {
    return name;
  }
  return name.replace(/[A-Z]/g, function (c) { return c.toLowerCase(); });
}

// ---------------------------------------------------------------------------------------------------------------------
// Media path location over the parsed tree
// ---------------------------------------------------------------------------------------------------------------------

function isMediaPrelude(selectorText) {
  return /^@media(?=[\s(]|$)/i.test(String(selectorText == null ? '' : selectorText).trim());
}

function normalizePath(path) {
  if (!Array.isArray(path)) return [];
  var out = [];
  for (var i = 0; i < path.length; i++) {
    var n = Number(path[i]);
    if (!Number.isInteger(n) || n < 0) return null; // invalid path shape
    out.push(n);
  }
  return out;
}

/**
 * Read and normalize the mediaPath carried by a `scope` prop.
 */
function scopePath(scope) {
  return normalizePath(scope && scope.mediaPath);
}

/**
 * Build the scope descriptor passed to the model/surgery helpers. The
 * `mediaPath` key is defined here so the component layer stays agnostic of the
 * wire shape.
 */
function scopeDescriptor(selector, path) {
  return {
    selector: String(selector == null ? '' : selector),
    mediaPath: normalizePath(path) || []
  };
}

/**
 * Direct children of `kids` that are complete-brace `@media` blocks, in source
 * order. Indexing is positional: two blocks with identical condition text are
 * still two entries. @supports / @layer / @container / @import etc. are ignored.
 */
function mediaDirectKids(kids) {
  var out = [];
  (kids || []).forEach(function (node) {
    if (node && node.type === COMMON.ATRULE && node.hasBraceBegin && node.hasBraceEnd && isMediaPrelude(node.selector)) {
      out.push(node);
    }
  });
  return out;
}

function scopeContextKey(path, selector) {
  return (Array.isArray(path) ? path.join('.') : '?') + '|' + String(selector == null ? '' : selector).trim();
}

/**
 * Resolve a mediaPath against an analyzed rule tree.
 * Returns { ok:true, path, chain:[{index,node,condition,mediaPath}], containerKids }
 * or { ok:false, error, atLevel, available }.
 * On failure the caller must show a location error and must NOT fall back to root.
 */
function resolveMediaPath(rules, path) {
  var normalized = normalizePath(path);
  if (normalized == null) {
    return { ok: false, error: 'mediaPath 必须是非负整数数组', atLevel: 0, available: 0 };
  }

  var containerKids = rules || [];
  var chain = [];

  for (var level = 0; level < normalized.length; level++) {
    var blocks = mediaDirectKids(containerKids);
    var index = normalized[level];
    if (index >= blocks.length) {
      return {
        ok: false,
        error: '媒体分支定位失败：第 ' + (level + 1) + ' 级序号 ' + index + ' 不存在（当前容器只有 ' + blocks.length + ' 个完整 @media 块）',
        atLevel: level,
        available: blocks.length,
        path: normalized
      };
    }
    var node = blocks[index];
    var mediaPath = normalized.slice(0, level + 1);
    chain.push({ index: index, node: node, condition: String(node.selector || '').trim(), mediaPath: mediaPath });
    containerKids = node.kids || [];
  }

  return { ok: true, path: normalized, chain: chain, containerKids: containerKids };
}

/**
 * Tree of every reachable media branch (for the page switcher).
 */
function branchTree(kids, basePath) {
  return mediaDirectKids(kids).map(function (node, i) {
    var path = basePath.concat(i);
    return {
      path: path,
      index: i,
      condition: String(node.selector || '').trim(),
      node: node,
      children: branchTree(node.kids || [], path)
    };
  });
}

function flattenBranches(tree, depth, out) {
  out = out || [];
  (tree || []).forEach(function (branch) {
    out.push({ path: branch.path, condition: branch.condition, depth: depth || 0, index: branch.index });
    flattenBranches(branch.children, (depth || 0) + 1, out);
  });
  return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Declaration value / !important handling
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Inspect a raw declaration value while ignoring `!` inside strings/comments.
 * Returns { important, value } where value is the value text with the
 * !important flag removed and surrounding whitespace trimmed. The original raw
 * text is always retained separately by callers.
 */
function inspectValue(rawValue) {
  var s = String(rawValue == null ? '' : rawValue);
  var n = s.length;
  var i = 0;
  var quote = null;
  var comment = false;
  var flagStart = -1;
  var flagEnd = -1;

  while (i < n) {
    var c = s.charAt(i);
    if (comment) {
      if (c === '*' && s.charAt(i + 1) === '/') { comment = false; i += 2; continue; }
      i++;
      continue;
    }
    if (quote) {
      if (c === '\\') { i += 2; continue; }
      if (c === quote) quote = null;
      i++;
      continue;
    }
    if (c === '"' || c === "'") { quote = c; i++; continue; }
    if (c === '/' && s.charAt(i + 1) === '*') { comment = true; i += 2; continue; }
    if (c === '!') {
      var j = i + 1;
      while (j < n && /\s/.test(s.charAt(j))) j++;
      if (/^important(?![\w-])/i.test(s.slice(j))) {
        flagStart = i;
        flagEnd = j + 'important'.length;
      }
      i++;
      continue;
    }
    i++;
  }

  if (flagStart < 0) {
    return { important: false, value: s.trim() };
  }
  var core = (s.slice(0, flagStart) + s.slice(flagEnd)).trim();
  return { important: true, value: core };
}

// ---------------------------------------------------------------------------------------------------------------------
// Scope model: inherited declarations + merged effective values
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Zero-based ordinal of each complete-brace ordinary style rule among the
 * direct kids of a container. (The container's @media blocks are type atrule
 * and are not counted; malformed rules without complete braces are not counted.)
 */
function ruleOrdinals(kids) {
  var map = new Map();
  var ord = -1;
  (kids || []).forEach(function (node) {
    if (node && node.type === COMMON.RULE && node.hasBraceBegin && node.hasBraceEnd) {
      ord++;
      map.set(node, ord);
    }
  });
  return map;
}

function declarationKeys(ruleNode) {
  var keys = new Set();
  (ruleNode.kids || []).forEach(function (d) {
    if (d && d.type === COMMON.DECLARATION && d.hasColon) keys.add(propertyKey(d.property));
  });
  return keys;
}

/**
 * Find the editor-owned rule node inside the resolved target container.
 * `ownedKeys` are the property keys currently owned by this context (from the
 * component ledger). We prefer the matching rule that contains every owned key;
 * otherwise the last matching complete rule (our insertion point is the end of
 * the container). With no known ownership we return null so an author rule is
 * never labelled as the editor's.
 */
function findOwnedRuleNode(containerKids, selectorKey, ownedKeys) {
  var matches = [];
  var ordinals = ruleOrdinals(containerKids);
  (containerKids || []).forEach(function (node) {
    if (node.type !== COMMON.RULE || !node.hasBraceBegin || !node.hasBraceEnd) return;
    if (String(node.selector || '').trim() !== selectorKey) return;
    matches.push({ node: node, ruleIndex: ordinals.get(node) });
  });
  if (!matches.length) return null;
  if (!ownedKeys || !ownedKeys.size) return null;

  for (var i = matches.length - 1; i >= 0; i--) {
    var keys = declarationKeys(matches[i].node);
    var all = true;
    ownedKeys.forEach(function (k) { if (!keys.has(k)) all = false; });
    if (all) return matches[i];
  }
  return matches[matches.length - 1];
}

/**
 * Build the full read model for one scope.
 *
 * @param rules      analyzed tree (analyze/identify output)
 * @param scope      { selector: string, mediaPath: number[] }
 * @param ownedKeys  optional Set/array of keys owned by the editor in this context
 */
function buildScopeModel(rules, scope, ownedKeys) {
  scope = scope || {};
  var selectorRaw = scope.selector == null ? '' : String(scope.selector);
  var selectorKey = selectorRaw.trim();
  var path = normalizePath(scope.mediaPath);
  var branches = flattenBranches(branchTree(rules || [], []));

  if (path == null) {
    return { ok: false, error: 'mediaPath 必须是非负整数数组', branches: branches, selector: selectorKey, path: [] };
  }

  var resolved = resolveMediaPath(rules, path);
  if (!resolved.ok) {
    return { ok: false, error: resolved.error, atLevel: resolved.atLevel, available: resolved.available, branches: branches, selector: selectorKey, path: path };
  }

  var ownedSet = ownedKeys ? new Set(ownedKeys) : new Set();
  var ownedMatch = findOwnedRuleNode(resolved.containerKids, selectorKey, ownedSet);
  var ownedNode = ownedMatch ? ownedMatch.node : null;

  // Global document order of every declaration (DFS in tree order == source order).
  var orderOf = new Map();
  var order = 0;
  (function tag(list) {
    (list || []).forEach(function (node) {
      if (!node) return;
      if (node.type === COMMON.DECLARATION) orderOf.set(node, order++);
      if (node.kids) tag(node.kids);
    });
  })(rules || []);

  // The contributing containers are the root plus every ancestor media level
  // along the path (the target container is the last one). Other media siblings
  // and deeper branches are deliberately excluded.
  var levels = [{ mediaPath: [], condition: '整表（根部）', kids: rules || [], isRoot: true }];
  resolved.chain.forEach(function (c) {
    levels.push({ mediaPath: c.mediaPath.slice(), condition: c.condition, kids: c.node.kids || [], isRoot: false });
  });

  var byKey = new Map();
  var firstOrder = new Map();

  levels.forEach(function (level) {
    var ordinals = ruleOrdinals(level.kids);
    level.kids.forEach(function (ruleNode) {
      if (ruleNode.type !== COMMON.RULE || !ruleNode.hasBraceBegin || !ruleNode.hasBraceEnd) return;
      if (String(ruleNode.selector || '').trim() !== selectorKey) return;

      var ruleIndex = ordinals.get(ruleNode);
      (ruleNode.kids || []).forEach(function (decl) {
        if (decl.type !== COMMON.DECLARATION || !decl.hasColon) return;
        var key = propertyKey(decl.property);
        var inspected = inspectValue(decl.value);
        var entry = {
          key: key,
          name: String(decl.property || '').trim(),
          rawValue: decl.value == null ? '' : String(decl.value),
          value: inspected.value,
          important: inspected.important,
          mediaPath: level.mediaPath.slice(),
          mediaLabel: level.condition,
          ruleIndex: ruleIndex,
          declId: decl.id,
          ruleId: ruleNode.id,
          order: orderOf.has(decl) ? orderOf.get(decl) : 0,
          editorOwned: ruleNode === ownedNode
        };
        if (!byKey.has(key)) byKey.set(key, []);
        byKey.get(key).push(entry);
        if (!firstOrder.has(key) || entry.order < firstOrder.get(key)) firstOrder.set(key, entry.order);
      });
    });
  });

  var rows = [];
  byKey.forEach(function (sources, key) {
    var sorted = sources.slice().sort(function (a, b) { return a.order - b.order; });
    // Merge: !important first, then the later declaration in source order.
    var winner = sorted[0];
    for (var i = 1; i < sorted.length; i++) {
      var candidate = sorted[i];
      if (candidate.important !== winner.important) {
        if (candidate.important) winner = candidate;
      } else if (candidate.order > winner.order) {
        winner = candidate;
      }
    }
    var local = null;
    for (var j = 0; j < sorted.length; j++) {
      if (sorted[j].editorOwned) { local = sorted[j]; break; }
    }
    rows.push({
      key: key,
      name: winner.name,
      sources: sorted,
      effective: { value: winner.value, important: winner.important, source: winner },
      local: local
    });
  });

  rows.sort(function (a, b) { return firstOrder.get(a.key) - firstOrder.get(b.key); });

  return {
    ok: true,
    selector: selectorKey,
    path: path,
    branches: branches,
    chain: resolved.chain,
    rows: rows,
    ownedRule: ownedMatch ? { ruleIndex: ownedMatch.ruleIndex, ruleId: ownedNode.id } : null,
    contextLabel: path.length ? resolved.chain[resolved.chain.length - 1].condition : '整表（根部）'
  };
}

// ---------------------------------------------------------------------------------------------------------------------
// Lightweight brace scanner for precise text surgery
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Scan CSS into a block tree with character ranges. Strings and comments are
 * respected so braces inside them do not count.
 *
 * frame = { prelude, open, close, complete, children, parent }
 * The returned root frame represents the whole stylesheet; its children are the
 * top-level brace blocks.
 */
function scanCssBlocks(css) {
  var s = String(css == null ? '' : css);
  var n = s.length;
  var root = { prelude: '', open: -1, close: n, complete: true, children: [], parent: null, isRoot: true };
  var stack = [root];
  var preludeStart = 0;
  var quote = null;
  var comment = false;

  for (var i = 0; i < n; i++) {
    var c = s.charAt(i);

    if (comment) {
      if (c === '*' && s.charAt(i + 1) === '/') { comment = false; i++; }
      continue;
    }
    if (quote) {
      if (c === '\\') { i++; continue; }
      if (c === quote) quote = null;
      continue;
    }
    if (c === '"' || c === "'") { quote = c; continue; }
    if (c === '/' && s.charAt(i + 1) === '*') { comment = true; i++; continue; }

    if (c === ';') {
      // A statement boundary (e.g. @import "x"; or a declaration) ends the
      // current header segment for the next block prelude.
      preludeStart = i + 1;
      continue;
    }

    if (c === '{') {
      var frame = stack[stack.length - 1];
      var block = {
        prelude: s.slice(preludeStart, i),
        open: i,
        close: -1,
        complete: false,
        children: [],
        parent: frame
      };
      frame.children.push(block);
      stack.push(block);
      preludeStart = i + 1;
      continue;
    }

    if (c === '}') {
      if (stack.length > 1) {
        var closed = stack.pop();
        closed.close = i;
        closed.complete = true;
      }
      preludeStart = i + 1;
    }
  }

  return { root: root, text: s };
}

/**
 * Locate the target container frame for a path using the text scanner.
 * Returns { ok, frame, path } where frame is the media block (with close index)
 * or the root frame for an empty path.
 */
function locateContextFrame(css, path) {
  var normalized = normalizePath(path);
  if (normalized == null) return { ok: false, error: 'bad path' };
  var scanned = scanCssBlocks(css);
  var frame = scanned.root;

  for (var level = 0; level < normalized.length; level++) {
    // Scanner blocks carry ranges; filter directly by the same media rule as
    // the tree resolver (complete-brace @media blocks, positional indexing).
    var blocks = frame.children.filter(function (b) {
      return b.complete && isMediaPrelude(b.prelude);
    });
    var index = normalized[level];
    if (index >= blocks.length) {
      return { ok: false, error: 'mediaPath out of range at level ' + level + ' (' + index + '/' + blocks.length + ')' };
    }
    frame = blocks[index];
  }
  return { ok: true, frame: frame, path: normalized, scanned: scanned };
}

// ---------------------------------------------------------------------------------------------------------------------
// Canonical editor-owned rule serialization
// ---------------------------------------------------------------------------------------------------------------------

/**
 * The one and only format used for editor-owned rules:
 *   \n.selector {\n  prop: value[ !important];\n...\n}\n
 */
function buildOwnedBlock(selector, decls) {
  var sel = String(selector == null ? '' : selector).trim();
  var lines = (decls || []).map(function (d) {
    var name = String(d.name == null ? d.key : d.name).trim();
    var value = String(d.value == null ? '' : d.value).trim();
    var line = '  ' + name + ': ' + value;
    if (d.important) line += ' !important';
    return line + ';';
  });
  return '\n' + sel + ' {\n' + lines.join('\n') + '\n}\n';
}

var CANONICAL_LINE = /^  ([^\s:][^:]*): ([\s\S]*);$/;

/**
 * Parse the body of a canonical owned block back into decls. Returns null when
 * the body is not in the editor's canonical shape (so we never claim an
 * arbitrary author rule as ours without ledger confirmation).
 */
function parseCanonicalBody(body) {
  var lines = String(body).split('\n');
  // body is expected to start with '\n' and end with '\n' (between the braces)
  if (lines.length < 3 || lines[0] !== '' || lines[lines.length - 1] !== '') return null;
  var decls = [];
  for (var i = 1; i < lines.length - 1; i++) {
    var line = lines[i];
    var m = line.match(CANONICAL_LINE);
    if (!m) return null;
    var name = m[1].trim();
    var rest = m[2];
    var important = false;
    var impMatch = rest.match(/^(.*?)\s*!important$/i);
    if (impMatch) { important = true; rest = impMatch[1]; }
    decls.push({ key: propertyKey(name), name: name, value: rest.trim(), important: important });
  }
  return decls;
}

/**
 * Find the editor-owned block for a context+selector in raw CSS.
 *
 * `knownDecls` ties recognition to the component's ownership ledger:
 *   - undefined: infer from the canonical shape (standalone callers/tests);
 *   - null:      no editor block is known -> never adopt an author lookalike;
 *   - array:     the ledger's declarations; select the canonical block whose
 *                key/name sequence matches (values may have drifted via tree
 *                edits).
 * Returns { t0, t1, decls, block } or null. t0/t1 are the exact span of the
 * canonical template (including its leading and trailing newlines).
 */
function findOwnedBlock(css, scope, knownDecls) {
  var selectorKey = String(scope.selector == null ? '' : scope.selector).trim();
  var located = locateContextFrame(css, scope.mediaPath);
  if (!located.ok) return null;
  var frame = located.frame;

  if (knownDecls === null) return null;

  var candidates = frame.children.filter(function (b) {
    return b.complete && String(b.prelude || '').trim() === selectorKey;
  });

  var wantKeys = null;
  if (Array.isArray(knownDecls)) {
    wantKeys = knownDecls.map(function (d) { return d.key; });
  }

  for (var i = candidates.length - 1; i >= 0; i--) {
    var b = candidates[i];
    var body = css.slice(b.open + 1, b.close);
    var decls = parseCanonicalBody(body);
    if (!decls) continue;

    if (wantKeys) {
      if (decls.length !== wantKeys.length) continue;
      var signatureOk = true;
      for (var k = 0; k < decls.length; k++) {
        if (decls[k].key !== wantKeys[k] || (knownDecls[k] && knownDecls[k].name && decls[k].name !== knownDecls[k].name)) {
          signatureOk = false;
          break;
        }
      }
      if (!signatureOk) continue;
    }

    // Coordinate map between the canonical template and the scanned braces.
    var prefixLen = 1 + selectorKey.length + 2; // '\n' + selector + ' ' + '{' -> '{' offset
    var t0 = b.open - (prefixLen - 1); // index of the template's leading '\n'
    var t1 = b.close + 2;               // '}' at b.close, then the template's trailing '\n'
    var text = css.slice(t0, t1);
    var rebuilt = buildOwnedBlock(selectorKey, decls);
    if (text === rebuilt) {
      return { t0: t0, t1: t1, decls: decls, block: b, text: text };
    }
  }
  return null;
}

/**
 * Create or update one local override property for a context+selector.
 * `entry` = { key?, name, value, important }.
 * `knownDecls` is the ledger state for this context (see findOwnedBlock).
 * Returns { ok, css, decls } or { ok:false, error }.
 */
function applyScopeUpsert(css, scope, entry, knownDecls) {
  css = String(css == null ? '' : css);
  var selectorKey = String(scope && scope.selector == null ? '' : scope.selector).trim();
  var path = normalizePath(scope && scope.mediaPath);
  if (path == null) return { ok: false, error: 'bad mediaPath' };

  var name = String(entry.name == null ? (entry.key || '') : entry.name).trim();
  var key = entry.key || propertyKey(name);
  var value = String(entry.value == null ? '' : entry.value).trim();
  var important = !!entry.important;

  var existing = findOwnedBlock(css, { selector: selectorKey, mediaPath: path }, knownDecls);
  var decls;
  var nextCss;

  if (existing) {
    decls = existing.decls.slice();
    var idx = -1;
    for (var i = 0; i < decls.length; i++) {
      if (decls[i].key === key) { idx = i; break; }
    }
    var nextDecl = { key: key, name: name || (idx >= 0 ? decls[idx].name : key), value: value, important: important };
    if (idx >= 0) {
      // Keep the original property spelling when updating the same key.
      nextDecl.name = decls[idx].name;
      decls[idx] = nextDecl;
    } else {
      decls.push(nextDecl);
    }
    var newText = buildOwnedBlock(selectorKey, decls);
    nextCss = css.slice(0, existing.t0) + newText + css.slice(existing.t1);
    return { ok: true, css: nextCss, decls: decls };
  }

  var located = locateContextFrame(css, path);
  if (!located.ok) return { ok: false, error: located.error };
  decls = [{ key: key, name: name || key, value: value, important: important }];
  var blockText = buildOwnedBlock(selectorKey, decls);

  var insertAt;
  if (path.length === 0) {
    insertAt = css.length; // root: end of file
  } else {
    insertAt = located.frame.close; // just before the target media block's closing brace
  }
  nextCss = css.slice(0, insertAt) + blockText + css.slice(insertAt);
  return { ok: true, css: nextCss, decls: decls };
}

/**
 * Withdraw one override property. Removes just that declaration; when it was the
 * last owned declaration, removes the whole editor rule together with the exact
 * newlines the editor added (pure inverse splice -> byte restoration).
 */
function applyScopeRemove(css, scope, key, knownDecls) {
  css = String(css == null ? '' : css);
  var selectorKey = String(scope && scope.selector == null ? '' : scope.selector).trim();
  var path = normalizePath(scope && scope.mediaPath);
  if (path == null) return { ok: false, error: 'bad mediaPath' };

  var existing = findOwnedBlock(css, { selector: selectorKey, mediaPath: path }, knownDecls);
  if (!existing) {
    return { ok: true, css: css, decls: [], removed: false };
  }

  var decls = existing.decls.filter(function (d) { return d.key !== key; });
  if (decls.length === 0) {
    var restored = css.slice(0, existing.t0) + css.slice(existing.t1);
    return { ok: true, css: restored, decls: [], removed: true };
  }

  var newText = buildOwnedBlock(selectorKey, decls);
  var nextCss = css.slice(0, existing.t0) + newText + css.slice(existing.t1);
  return { ok: true, css: nextCss, decls: decls, removed: true };
}

/**
 * Read the current editor-owned declarations for a context (null when absent).
 */
function readOwnedDecls(css, scope) {
  var existing = findOwnedBlock(css, scope);
  return existing ? existing.decls : null;
}

module.exports = {
  propertyKey: propertyKey,
  isMediaPrelude: isMediaPrelude,
  normalizePath: normalizePath,
  scopePath: scopePath,
  scopeDescriptor: scopeDescriptor,
  mediaDirectKids: mediaDirectKids,
  scopeContextKey: scopeContextKey,
  resolveMediaPath: resolveMediaPath,
  branchTree: branchTree,
  flattenBranches: flattenBranches,
  inspectValue: inspectValue,
  buildScopeModel: buildScopeModel,
  scanCssBlocks: scanCssBlocks,
  locateContextFrame: locateContextFrame,
  buildOwnedBlock: buildOwnedBlock,
  parseCanonicalBody: parseCanonicalBody,
  findOwnedBlock: findOwnedBlock,
  applyScopeUpsert: applyScopeUpsert,
  applyScopeRemove: applyScopeRemove,
  readOwnedDecls: readOwnedDecls
};

},
"lib/utils/shorten.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _default = function _default(blob, count) {
  return blob.substr(0, count) + '…';
};

exports["default"] = _default;
},
"lib/utils/stringify.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _COMMON = require("./COMMON.js");

function _createForOfIteratorHelper(o, allowArrayLike) { var it = typeof Symbol !== "undefined" && o[Symbol.iterator] || o["@@iterator"]; if (!it) { if (Array.isArray(o) || (it = _unsupportedIterableToArray(o)) || allowArrayLike && o && typeof o.length === "number") { if (it) o = it; var i = 0; var F = function F() {}; return { s: F, n: function n() { if (i >= o.length) return { done: true }; return { done: false, value: o[i++] }; }, e: function e(_e) { throw _e; }, f: F }; } throw new TypeError("Invalid attempt to iterate non-iterable instance.\nIn order to be iterable, non-array objects must have a [Symbol.iterator]() method."); } var normalCompletion = true, didErr = false, err; return { s: function s() { it = it.call(o); }, n: function n() { var step = it.next(); normalCompletion = step.done; return step; }, e: function e(_e2) { didErr = true; err = _e2; }, f: function f() { try { if (!normalCompletion && it["return"] != null) it["return"](); } finally { if (didErr) throw err; } } }; }

function _unsupportedIterableToArray(o, minLen) { if (!o) return; if (typeof o === "string") return _arrayLikeToArray(o, minLen); var n = Object.prototype.toString.call(o).slice(8, -1); if (n === "Object" && o.constructor) n = o.constructor.name; if (n === "Map" || n === "Set") return Array.from(o); if (n === "Arguments" || /^(?:Ui|I)nt(?:8|16|32)(?:Clamped)?Array$/.test(n)) return _arrayLikeToArray(o, minLen); }

function _arrayLikeToArray(arr, len) { if (len == null || len > arr.length) len = arr.length; for (var i = 0, arr2 = new Array(len); i < len; i++) { arr2[i] = arr[i]; } return arr2; }

/**
 *
 */
var stringify = function stringify(kids) {
  return flatten(kids).join('');
};
/**
 *
 */


var flatten = function flatten(kids) {
  var accumulator = arguments.length > 1 && arguments[1] !== undefined ? arguments[1] : [];

  var _iterator = _createForOfIteratorHelper(kids),
      _step;

  try {
    for (_iterator.s(); !(_step = _iterator.n()).done;) {
      var item = _step.value;

      switch (item.type) {
        case _COMMON.ATRULE:
        case _COMMON.RULE:
          accumulator.push(item.selector + (item.hasBraceBegin ? '{' : ''));

          if (item.kids && item.kids.length) {
            flatten(item.kids, accumulator);
          }

          accumulator.push((item.hasBraceEnd ? '}' : '') + (item.hasSemicolon ? ';' : ''));
          break;

        case _COMMON.DECLARATION:
          accumulator.push(item.property + (item.hasColon ? ':' : '') + item.value + (item.hasSemicolon ? ';' : ''));
          break;

        case _COMMON.COMMENT:
          accumulator.push(item.prefix + '/*' + item.content + (item.hasSlashEnd ? '*/' : ''));
          break;

        default: // nothing

      }
    }
  } catch (err) {
    _iterator.e(err);
  } finally {
    _iterator.f();
  }

  return accumulator;
};

var _default = stringify;
exports["default"] = _default;
},
"lib/utils/stylize.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports.releaseStyling = exports.prepareStyling = exports["default"] = void 0;

/*
A quick-and-dirty simulation of JSS.
*/
var PREFIX = 'rse';
var SEPARATOR = '-';

var dashConverter = function dashConverter(match) {
  return '-' + match.toLowerCase();
};

var registry = {};
var cssCollection = [];
var style = document.createElement('style');
var count = 0;
/**
 *
 */

var stylize = function stylize(name, classes) {
  var output = {};
  var css = collect(name, classes, output);
  var index = registry[name];

  if (index === undefined) {
    registry[name] = cssCollection.push(css) - 1;
  } else {
    cssCollection[index] = css;
  }

  return output;
};
/**
 *
 */


var collect = function collect(name, classes) {
  var accumulator = arguments.length > 2 && arguments[2] !== undefined ? arguments[2] : {};
  var css = '';

  for (var selector in classes) {
    var block = classes[selector];
    var className = PREFIX + SEPARATOR + name + SEPARATOR + selector;
    css += '.' + className + '{\r\n';
    var nested = {};

    for (var property in block) {
      var value = block[property];

      if (property.indexOf('&') >= 0) {
        // this is in fact a nested selector, not a declaration
        var resolved = property.replace(/&/g, selector);
        nested[resolved] = value;
        continue;
      }

      var cssProperty = property.replace(/([A-Z])/g, dashConverter);
      var cssValue = value + (typeof value === 'number' ? 'px' : '');
      css += ' ' + cssProperty + ':' + cssValue + ';\r\n';
    }

    css += '}\r\n';

    if (Object.keys(nested).length) {
      css += collect(name, nested);
    }

    accumulator[selector] = className;
  }

  return css;
};
/**
 *
 */


var prepareStyling = function prepareStyling() {
  count++;

  if (count === 1) {
    // TODO: study impact on hot loading
    style.innerHTML = cssCollection.join('');
    document.head.appendChild(style);
  }
};
/**
 *
 */


exports.prepareStyling = prepareStyling;

var releaseStyling = function releaseStyling() {
  count--;

  if (count === 0) {
    document.head.removeChild(style);
    style.innerHTML = '';
  }
};

exports.releaseStyling = releaseStyling;
var _default = stylize;
exports["default"] = _default;
},
"lib/utils/unignore.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports["default"] = void 0;

var _COMMON = require("./COMMON.js");

var _modify2 = _interopRequireDefault(require("./modify.js"));

var _stringify = _interopRequireDefault(require("./stringify.js"));

function _interopRequireDefault(obj) { return obj && obj.__esModule ? obj : { "default": obj }; }

function _createForOfIteratorHelper(o, allowArrayLike) { var it = typeof Symbol !== "undefined" && o[Symbol.iterator] || o["@@iterator"]; if (!it) { if (Array.isArray(o) || (it = _unsupportedIterableToArray(o)) || allowArrayLike && o && typeof o.length === "number") { if (it) o = it; var i = 0; var F = function F() {}; return { s: F, n: function n() { if (i >= o.length) return { done: true }; return { done: false, value: o[i++] }; }, e: function e(_e) { throw _e; }, f: F }; } throw new TypeError("Invalid attempt to iterate non-iterable instance.\nIn order to be iterable, non-array objects must have a [Symbol.iterator]() method."); } var normalCompletion = true, didErr = false, err; return { s: function s() { it = it.call(o); }, n: function n() { var step = it.next(); normalCompletion = step.done; return step; }, e: function e(_e2) { didErr = true; err = _e2; }, f: function f() { try { if (!normalCompletion && it["return"] != null) it["return"](); } finally { if (didErr) throw err; } } }; }

function _unsupportedIterableToArray(o, minLen) { if (!o) return; if (typeof o === "string") return _arrayLikeToArray(o, minLen); var n = Object.prototype.toString.call(o).slice(8, -1); if (n === "Object" && o.constructor) n = o.constructor.name; if (n === "Map" || n === "Set") return Array.from(o); if (n === "Arguments" || /^(?:Ui|I)nt(?:8|16|32)(?:Clamped)?Array$/.test(n)) return _arrayLikeToArray(o, minLen); }

function _arrayLikeToArray(arr, len) { if (len == null || len > arr.length) len = arr.length; for (var i = 0, arr2 = new Array(len); i < len; i++) { arr2[i] = arr[i]; } return arr2; }

/**
 *
 */
var unignore = function unignore(rules, id) {
  var _modify = (0, _modify2["default"])(rules, id, {}),
      freshRules = _modify.freshRules,
      freshNode = _modify.freshNode; // blank change to get the `freshNode`


  if (freshNode.type === _COMMON.COMMENT) {
    unignoreComment(freshNode);
  } else {
    unignoreKids(freshNode.kids);
  }

  return (0, _stringify["default"])(freshRules);
};
/**
 *
 */


var unignoreComment = function unignoreComment(node) {
  var prefix = node.prefix; // backup

  var content = node.content.split(_COMMON.SLASH_SUBSTITUTE + '*').join('/*').split('*' + _COMMON.SLASH_SUBSTITUTE).join('*/');

  for (var key in node) {
    delete node[key];
  }

  Object.assign(node, {
    type: _COMMON.RULE,
    // could also be ATRULE or DECLARATION, because it's just temporary
    selector: prefix + content
  });
};
/**
 *
 */


var unignoreKids = function unignoreKids(kids) {
  var _iterator = _createForOfIteratorHelper(kids),
      _step;

  try {
    for (_iterator.s(); !(_step = _iterator.n()).done;) {
      var item = _step.value;

      if (item.type === _COMMON.COMMENT) {
        unignoreComment(item);
      } else {
        if (item.kids && item.kids.length) {
          unignoreKids(item.kids);
        }
      }
    }
  } catch (err) {
    _iterator.e(err);
  } finally {
    _iterator.f();
  }
};

var _default = unignore;
exports["default"] = _default;
},
"lib/utils/validate.js":function(require,module,exports){
"use strict";

Object.defineProperty(exports, "__esModule", {
  value: true
});
exports.destroyPlayground = exports["default"] = void 0;

var _COMMON = require("./COMMON");

function _createForOfIteratorHelper(o, allowArrayLike) { var it = typeof Symbol !== "undefined" && o[Symbol.iterator] || o["@@iterator"]; if (!it) { if (Array.isArray(o) || (it = _unsupportedIterableToArray(o)) || allowArrayLike && o && typeof o.length === "number") { if (it) o = it; var i = 0; var F = function F() {}; return { s: F, n: function n() { if (i >= o.length) return { done: true }; return { done: false, value: o[i++] }; }, e: function e(_e) { throw _e; }, f: F }; } throw new TypeError("Invalid attempt to iterate non-iterable instance.\nIn order to be iterable, non-array objects must have a [Symbol.iterator]() method."); } var normalCompletion = true, didErr = false, err; return { s: function s() { it = it.call(o); }, n: function n() { var step = it.next(); normalCompletion = step.done; return step; }, e: function e(_e2) { didErr = true; err = _e2; }, f: function f() { try { if (!normalCompletion && it["return"] != null) it["return"](); } finally { if (didErr) throw err; } } }; }

function _unsupportedIterableToArray(o, minLen) { if (!o) return; if (typeof o === "string") return _arrayLikeToArray(o, minLen); var n = Object.prototype.toString.call(o).slice(8, -1); if (n === "Object" && o.constructor) n = o.constructor.name; if (n === "Map" || n === "Set") return Array.from(o); if (n === "Arguments" || /^(?:Ui|I)nt(?:8|16|32)(?:Clamped)?Array$/.test(n)) return _arrayLikeToArray(o, minLen); }

function _arrayLikeToArray(arr, len) { if (len == null || len > arr.length) len = arr.length; for (var i = 0, arr2 = new Array(len); i < len; i++) { arr2[i] = arr[i]; } return arr2; }

var sheet;
var BASE64_TEMP = ';base64,0';
var base64Pattern = /;base64,[a-zA-Z/0-9+=]*/g;
/**
 *
 */

var validate = function validate(list) {
  sheet = sheet || createPlayground(); // lazy initialization

  validateRules(list, '', '', '');
  return list;
};
/**
 *
 */


var validateRules = function validateRules(list, parentPrefix, parentSuffix, parentFingerprint) {
  var _iterator = _createForOfIteratorHelper(list),
      _step;

  try {
    for (_iterator.s(); !(_step = _iterator.n()).done;) {
      var rule = _step.value;

      if (rule.type === _COMMON.COMMENT) {
        continue;
      }

      var adaptedSelector = rule.selector.split('&').join('#x'); // act as if `&` is valid

      var rulePrefix = parentPrefix + adaptedSelector + (rule.hasBraceBegin ? '{' : '');
      var ruleSuffix = (rule.hasBraceEnd ? '}' : '') + (rule.hasSemicolon ? ';' : '') + parentSuffix;
      var fingerprint = inAndOut(rulePrefix + ruleSuffix);

      if (fingerprint !== parentFingerprint) {
        // the browser accepted our rule
        rule.isValid = true;

        if (rule.kids.length) {
          if (rule.type === _COMMON.ATRULE) {
            validateRules(rule.kids, rulePrefix, ruleSuffix, fingerprint);
          } else {
            // RULE
            validateDeclarations(rule.kids, rulePrefix, ruleSuffix, fingerprint);
          }
        }
      } else {
        rule.isValid = false;

        if (rule.kids.length) {
          invalidateChildren(rule.kids);
        }
      }
    }
  } catch (err) {
    _iterator.e(err);
  } finally {
    _iterator.f();
  }
};
/**
 *
 */


var validateDeclarations = function validateDeclarations(list, parentPrefix, parentSuffix, parentFingerprint) {
  var fingerprint = parentFingerprint;
  var block = '';

  for (var i = list.length - 1; i >= 0; i--) {
    // we traverse backwards to detect overruled declarations
    var declaration = list[i];

    if (declaration.type === _COMMON.COMMENT) {
      continue;
    }

    block = (declaration.hasSemicolon ? ';' : '') + block;
    var safeDeclarationValue = declaration.value.replace(base64Pattern, BASE64_TEMP);
    block = declaration.property + (declaration.hasColon ? ':' : '') + safeDeclarationValue + block;
    var freshFingerprint = inAndOut(parentPrefix + block + parentSuffix);

    if (fingerprint !== freshFingerprint) {
      // the browser accepted our declaration
      declaration.isValid = true;
      fingerprint = freshFingerprint;
    } else {
      declaration.isValid = false;
    }
  }
};
/**
 *
 */


var invalidateChildren = function invalidateChildren(list) {
  var _iterator2 = _createForOfIteratorHelper(list),
      _step2;

  try {
    for (_iterator2.s(); !(_step2 = _iterator2.n()).done;) {
      var item = _step2.value;

      if (item.type === _COMMON.COMMENT) {
        continue;
      }

      item.isValid = false;
      var kids = item.kids;

      if (kids && kids.length) {
        invalidateChildren(kids);
      }
    }
  } catch (err) {
    _iterator2.e(err);
  } finally {
    _iterator2.f();
  }
};
/**
 *
 */


var inAndOut = function inAndOut(blob) {
  var index;

  try {
    index = sheet.insertRule(blob);
  } catch (e) {// console.log(e);
  }

  if (index >= 0) {
    var fingerprint = sheet.cssRules[index].cssText;
    sheet.deleteRule(index);
    return fingerprint;
  }

  return '';
};
/**
 *
 * Note: DocumentFragment doesn't work because it doesn't compute styles.
 */


var createPlayground = function createPlayground() {
  var iframe = document.createElement('iframe');
  iframe.style.display = 'none';
  document.head.appendChild(iframe);
  var iframeDocument = iframe.contentWindow.document;
  var style = iframeDocument.createElement('style');
  iframeDocument.head.appendChild(style); // Important: Since Chrome 80 (or so), we need to remove the iframe AFTER we added the style.

  document.head.removeChild(iframe);
  return style.sheet;
};
/**
 *
 */


var destroyPlayground = function destroyPlayground() {
  sheet = null;
};

exports.destroyPlayground = destroyPlayground;
var _default = validate;
exports["default"] = _default;
}};const cache={};function load(id){if(id==='react')return window.React;if(cache[id])return cache[id].exports;let m=cache[id]={exports:{}};let base=id.split('/').slice(0,-1);modules[id](function(name){if(name==='react')return window.React;let parts=base.concat(name.split('/')),out=[];for(let p of parts){if(p==='..')out.pop();else if(p!=='.')out.push(p)}let key=out.join('/');if(!key.endsWith('.js'))key+='.js';return load(key)},m,m.exports);return m.exports}window.StyleWorkbench=load('lib/index.js')})();