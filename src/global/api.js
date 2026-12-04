/* ======= Global API ======= */

/**
 * Configuration of Moon
 */
Moon.config = {
  silent: ("__ENV__" === "production") || (typeof console === 'undefined'),
  keyCodes: function(keyCodes) {
    extend(eventModifiers, keyCodes);
  }
}

/**
 * Version of Moon
 */
Moon.version = '__VERSION__';

/**
 * Moon Utilities
 */
Moon.util = {
  noop: noop,
  error: error,
  log: log,
  extend: extend,
  m: m
}

/**
 * Runs an external Plugin
 * @param {Object} plugin
 * @param {Object} options
 */
Moon.use = function(plugin, options) {
  plugin.init(Moon, options);
}

/**
 * Compiles HTML to a Render Function
 * @param {String} template
 * @return {Function} render function
 */
Moon.compile = function(template) {
  return compile(template);
}

/**
 * Runs a Task After Update Queue
 * @param {Function} task
 */
Moon.nextTick = function(task) {
  setTimeout(task, 0);
}

/**
 * Creates a Directive
 * @param {String} name
 * @param {Function} action
 */
Moon.directive = function(name, action) {
  directives["m-" + name] = action;
}

/**
 * Creates a Component
 * @param {String} name
 * @param {Object} options
 */
Moon.component = function(name, options) {
  let Parent = this;

  if(options.name !== undefined) {
    name = options.name;
  } else {
    options.name = name;
  }

  if(options.data !== undefined && typeof options.data !== "function") {
    error("In components, data must be a function returning an object");
  }

  function MoonComponent() {
    Moon.call(this, options);
  }

  MoonComponent.prototype = Object.create(Parent.prototype);
  MoonComponent.prototype.constructor = MoonComponent;

  MoonComponent.prototype.init = function() {
    callHook(this, 'init');

    const options = this.$options;
    this.$destroyed = false;
    defineProperty(this, "$props", options.props, []);

    const template = options.template;
    this.$template = template;

    if(this.$render === noop) {
      this.$render = Moon.compile(template);
    }
  }

  components[name] = {
    CTor: MoonComponent,
    options: options
  };

  return MoonComponent;
}

/**
 * Renders a Class in Array/Object Form
 * @param {Array|Object|String} classNames
 * @return {String} renderedClassNames
 */
Moon.renderClass = function(classNames) {
  if(typeof classNames === "string") {
    // If they are a string, no need for any more processing
    return classNames;
  }

  let renderedClassNames = "";
  if(Array.isArray(classNames)) {
    // It's an array, so go through them all and generate a string
    for(let i = 0; i < classNames.length; i++) {
      renderedClassNames += `${Moon.renderClass(classNames[i])} `;
    }
  } else if(typeof classNames === "object") {
    // It's an object, so to through and render them to a string if the corresponding condition is truthy
    for(let className in classNames) {
      if(classNames[className]) {
        renderedClassNames += `${className} `;
      }
    }
  }

  // Remove trailing space and return
  renderedClassNames = renderedClassNames.slice(0, -1);
  return renderedClassNames;
}

/**
 * Renders "m-for" Directive Array
 * @param {Array|Object|Number} iteratable
 * @param {Function} item
 */
Moon.renderLoop = function(iteratable, item) {
  let items = null;

  if(Array.isArray(iteratable)) {
    items = new Array(iteratable.length);

    // Iterate through the array
    for(let i = 0; i < iteratable.length; i++) {
      items[i] = item(iteratable[i], i);
    }
  } else if(typeof iteratable === "object") {
    items = [];

    // Iterate through the object
    for(let key in iteratable) {
      items.push(item(iteratable[key], key));
    }
  } else if(typeof iteratable === "number") {
    items = new Array(iteratable);

    // Repeat a certain amount of times
    for(let i = 0; i < iteratable; i++) {
      items[i] = item(i + 1, i);
    }
  }

  return items;
}

/**
 * Renders an Event Modifier
 * @param {Number} keyCode
 * @param {String} modifier
 */
 Moon.renderEventModifier = function(keyCode, modifier) {
  return keyCode === eventModifiers[modifier];
 }

/**
 * Resolves one serialized model segment into a property key.
 * Dynamic variables are evaluated against the captured loop scope;
 * names not introduced by a loop are read from the instance data.
 * Dot-member chains walk their object before being used as a key.
 */
const resolveModelSegment = function(segment, scope, instance) {
  if(segment.k !== undefined) {
    return segment.k;
  }
  if(segment.i !== undefined) {
    return segment.i;
  }
  if(segment.c !== undefined) {
    const names = segment.c;
    let value;
    if(Object.prototype.hasOwnProperty.call(scope, names[0])) {
      value = scope[names[0]];
    } else {
      value = instance.get(names[0]);
    }
    for(let i = 1; i < names.length; i++) {
      value = value[names[i]];
    }
    return value;
  }
  const name = segment.v;
  if(Object.prototype.hasOwnProperty.call(scope, name)) {
    return scope[name];
  }
  return instance.get(name);
}

/**
 * Writes an m-model value back through its owning loop instance's
 * collection slot and notifies the binding's real data root.
 *
 * The plan ({root, notify, segments}) is walked exactly once: each
 * intermediate member is read a single time, dynamic bracket variables
 * are evaluated at event time, and string keys (which may contain dots
 * or spaces) are kept atomic because segments are never joined into a
 * dotted string.
 *
 * @param {Object} instance Moon instance
 * @param {Object} plan     serialized binding plan
 * @param {Object} scope    loop alias values captured at render time
 * @param {Any}    val      value coming from the DOM event
 */
Moon.setModel = function(instance, plan, scope, val) {
  const observer = instance.$observer;
  const segments = plan.segments;

  if(segments.length === 0) {
    // Bare data root binding: keep the classic set() semantics, including
    // custom computed setters.
    instance.set(plan.root, val);
    return;
  }

  // Single walk from the data root to the parent of the target slot
  let target = instance.get(plan.root);
  for(let i = 0; i < segments.length - 1; i++) {
    target = target[resolveModelSegment(segments[i], scope, instance)];
  }

  // Assign directly into the final slot (replaces array slots for bare
  // loop item aliases instead of mutating callback locals)
  target[resolveModelSegment(segments[segments.length - 1], scope, instance)] = val;

  // Invoke a custom setter registered on the notified root, if any
  const setter = observer.setters[plan.notify];
  if(setter !== undefined) {
    setter.call(instance, val);
  }

  // Notify the real data root (e.g. "groups"), never a synthesized alias
  observer.notify(plan.notify, val);

  // Queue a build
  queueBuild(instance);
}
