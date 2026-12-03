//==================================================================================================
//SECTION COMMIT HELPERS
//==================================================================================================

function sectionTypeError(message) {
  var error = new TypeError(message);
  error.sectionConfig = true;
  return error;
}

function sectionIsPlainObject(value) {
  if (value === null || typeof value !== 'object') return false;
  if (Object.prototype.toString.call(value) !== '[object Object]') return false;
  var proto = Object.getPrototypeOf(value);
  return proto === null || Object.getPrototypeOf(proto) === null;
}

function sectionClone(value) {
  if (_.isArray(value)) {
    var array = [];
    for (var i = 0; i < value.length; i++) array.push(sectionClone(value[i]));
    return array;
  }
  if (sectionIsPlainObject(value)) {
    var copy = {};
    for (var key in value) {
      if (Object.prototype.hasOwnProperty.call(value, key)) copy[key] = sectionClone(value[key]);
    }
    return copy;
  }
  return value;
}

function isPromiseLike(value) {
  return !!value && (typeof value === 'object' || typeof value === 'function') && typeof value.then === 'function';
}

function sectionParsePath(path, label) {
  if (!_.isString(path) || !path.length) throw sectionTypeError((label || 'Path') + ' must be a non-empty string');
  var segments = path.split('.');
  for (var i = 0; i < segments.length; i++) {
    if (!segments[i]) throw sectionTypeError("Invalid path: '" + path + "'");
  }
  return segments;
}

function sectionIsObjectEditor(editor) {
  return !!(editor && editor.nestedForm && editor.schema && editor.schema.subSchema);
}

function sectionResolveField(rootForm, segments, label) {
  var form = rootForm;
  for (var i = 0; i < segments.length; i++) {
    var key = segments[i];
    var field = form.fields && form.fields[key];
    if (!field) throw sectionTypeError((label || 'Field') + " path not found: '" + segments.join('.') + "'");
    if (i === segments.length - 1) return {field: field, form: form, editor: field.editor};
    if (!sectionIsObjectEditor(field.editor) || !field.editor.nestedForm) {
      throw sectionTypeError((label || 'Field') + " path is not an Object: '" + segments.slice(0, i + 1).join('.') + "'");
    }
    form = field.editor.nestedForm;
  }
  throw sectionTypeError((label || 'Field') + " path not found: '" + segments.join('.') + "'");
}

/**
 * Returns the section-local leaf key for a dependency path, or null when the
 * dependency is outside the committed section.
 */
function localLeafKey(rootSegments, leaves, depPath) {
  var segments = depPath.split('.'), prefixLength = rootSegments.length;
  if (segments.length === prefixLength) {
    //A bare sibling key only names a local leaf when the section is top-level.
    if (prefixLength === 1 && leaves[segments[0]]) return segments[0];
    return null;
  }
  if (segments.length === prefixLength + 1) {
    var prefixMatches = true;
    for (var i = 0; i < prefixLength; i++) {
      if (segments[i] !== rootSegments[i]) { prefixMatches = false; break; }
    }
    if (prefixMatches && leaves[segments[prefixLength]]) return segments[prefixLength];
  }
  return null;
}

function sectionGetModelValue(model, segments) {
  var value = model.get(segments[0]);
  for (var i = 1; i < segments.length; i++) {
    if (!sectionIsPlainObject(value) || !Object.prototype.hasOwnProperty.call(value, segments[i])) return undefined;
    value = value[segments[i]];
  }
  return value;
}

function sectionSetObjectPath(object, segments, value, startIndex) {
  var current = object;
  for (var i = startIndex; i < segments.length - 1; i++) {
    var key = segments[i];
    if (!sectionIsPlainObject(current[key])) current[key] = {};
    current = current[key];
  }
  current[segments[segments.length - 1]] = value;
}

function sectionPruneEmpty(object) {
  for (var key in object) {
    if (!Object.prototype.hasOwnProperty.call(object, key)) continue;
    if (sectionIsPlainObject(object[key])) {
      sectionPruneEmpty(object[key]);
      if (!_.keys(object[key]).length) delete object[key];
    }
  }
  return object;
}

function sectionNormalizeError(error) {
  if (_.isString(error)) return {type: 'invalid', message: error};
  return error;
}

function sectionPrepareError(error) {
  var message;
  if (error && _.isString(error.message)) message = error.message;
  else if (error === undefined || error === null) message = 'Prepare failed';
  else message = String(error);
  return {type: 'prepare', message: message};
}


/**
 * Builds the participating-only projection of the working candidate, pruning
 * empty ancestor objects.
 */
function buildSectionProjection(state) {
  var projection = sectionClone(state.working);
  _.each(_.keys(projection), function(key) {
    if (!state.leaves[key] || state.participate[key] !== true) delete projection[key];
  });
  sectionPruneEmpty(projection);
  return projection;
}

/**
 * Reads a declared dependency from the working candidate (for in-section
 * leaves) or from the external snapshot. Only normalized, previously-computed
 * local values are exposed.
 */
function readSectionDependency(state, depPath, key) {
  var localKey = localLeafKey(state.rootSegments, state.leaves, depPath);
  if (localKey !== null && _.indexOf(state.inSectionDeps[key], localKey) === -1) {
    throw sectionTypeError("Field '" + key + "' may not read undeclared dependency '" + depPath + "'");
  }
  if (localKey !== null) return state.working[localKey];
  if (state.externalSnapshot.hasOwnProperty(depPath)) return state.externalSnapshot[depPath];
  throw sectionTypeError("Dependency not available: '" + depPath + "'");
}

/**
 * Publishes conditional visibility for all leaves in one pass.
 */
function applySectionVisibility(state) {
  var sectionForm = state.sectionForm;
  _.each(state.leafKeys, function(key) {
    var field = sectionForm.fields[key];
    if (!field) return;
    if (state.participate[key] === true) {
      field.show && field.show();
      field.enable && field.enable();
    } else {
      field.hide && field.hide();
      field.disable && field.disable();
    }
  });
}

//==================================================================================================
//FORM
//==================================================================================================

var Form = Backbone.View.extend({

  events: {
    'submit': function(event) {
      this.trigger('submit', event);
    }
  },

  /**
   * Constructor
   *
   * @param {Object} [options.schema]
   * @param {Backbone.Model} [options.model]
   * @param {Object} [options.data]
   * @param {String[]|Object[]} [options.fieldsets]
   * @param {String[]} [options.fields]
   * @param {String} [options.idPrefix]
   * @param {Form.Field} [options.Field]
   * @param {Form.Fieldset} [options.Fieldset]
   * @param {Function} [options.template]
   * @param {Boolean|String} [options.submitButton]
   */
  initialize: function(options) {
    var self = this;

    //Merge default options
    options = this.options = _.extend({
      submitButton: false
    }, options);

    //Find the schema to use
    var schema = this.schema = (function() {
      //Prefer schema from options
      if (options.schema) return _.result(options, 'schema');

      //Then schema on model
      var model = options.model;
      if (model && model.schema) return _.result(model, 'schema');

      //Then built-in schema
      if (self.schema) return _.result(self, 'schema');

      //Fallback to empty schema
      return {};
    })();

    //Store important data
    _.extend(this, _.pick(options, 'model', 'data', 'idPrefix', 'templateData'));

    //Override defaults
    var constructor = this.constructor;
    this.template = options.template || this.template || constructor.template;
    this.Fieldset = options.Fieldset || this.Fieldset || constructor.Fieldset;
    this.Field = options.Field || this.Field || constructor.Field;
    this.NestedField = options.NestedField || this.NestedField || constructor.NestedField;

    //Check which fields will be included (defaults to all)
    var selectedFields = this.selectedFields = options.fields || _.keys(schema);

    //Create fields
    var fields = this.fields = {};

    _.each(selectedFields, _.bind(function(key) {
      var fieldSchema = schema[key];
      fields[key] = this.createField(key, fieldSchema);
    }, this));

    //Create fieldsets
    var fieldsetSchema = options.fieldsets || _.result(this, 'fieldsets') || _.result(this.model, 'fieldsets') || [selectedFields],
        fieldsets = this.fieldsets = [];

    _.each(fieldsetSchema, _.bind(function(itemSchema) {
      this.fieldsets.push(this.createFieldset(itemSchema));
    }, this));
  },

  /**
   * Creates a Fieldset instance
   *
   * @param {String[]|Object[]} schema       Fieldset schema
   *
   * @return {Form.Fieldset}
   */
  createFieldset: function(schema) {
    var options = {
      schema: schema,
      fields: this.fields,
      legend: schema.legend || null
    };

    return new this.Fieldset(options);
  },

  /**
   * Creates a Field instance
   *
   * @param {String} key
   * @param {Object} schema       Field schema
   *
   * @return {Form.Field}
   */
  createField: function(key, schema) {
    var options = {
      form: this,
      key: key,
      schema: schema,
      idPrefix: this.idPrefix
    };

    if (this.model) {
      options.model = this.model;
    } else if (this.data) {
      options.value = this.data[key];
    } else {
      options.value = undefined;
    }

    var field = new this.Field(options);

    this.listenTo(field.editor, 'all', this.handleEditorEvent);

    return field;
  },

  /**
   * Callback for when an editor event is fired.
   * Re-triggers events on the form as key:event and triggers additional form-level events
   *
   * @param {String} event
   * @param {Editor} editor
   */
  handleEditorEvent: function(event, editor) {
    //Re-trigger editor events on the form
    var formEvent = editor.key+':'+event;

    this.trigger.call(this, formEvent, this, editor, Array.prototype.slice.call(arguments, 2));

    //Trigger additional events
    switch (event) {
      case 'change':
        this.trigger('change', this);
        break;

      case 'focus':
        if (!this.hasFocus) this.trigger('focus', this);
        break;

      case 'blur':
        if (this.hasFocus) {
          //TODO: Is the timeout etc needed?
          var self = this;
          setTimeout(function() {
            var focusedField = _.find(self.fields, function(field) {
              return field.editor.hasFocus;
            });

            if (!focusedField) self.trigger('blur', self);
          }, 0);
        }
        break;
    }
  },

  templateData: function() {
    var options = this.options;

    return {
      submitButton: options.submitButton
    }
  },

  render: function() {
    var self = this,
        fields = this.fields,
        $ = Backbone.$;

    //Render form
    var $form = $($.trim(this.template(_.result(this, 'templateData'))));

    //Render standalone editors
    $form.find('[data-editors]').add($form).each(function(i, el) {
      var $container = $(el),
          selection = $container.attr('data-editors');

      if (_.isUndefined(selection)) return;

      //Work out which fields to include
      var keys = (selection == '*')
        ? self.selectedFields || _.keys(fields)
        : selection.split(',');

      //Add them
      _.each(keys, function(key) {
        var field = fields[key];

        $container.append(field.editor.render().el);
      });
    });

    //Render standalone fields
    $form.find('[data-fields]').add($form).each(function(i, el) {
      var $container = $(el),
          selection = $container.attr('data-fields');

      if (_.isUndefined(selection)) return;

      //Work out which fields to include
      var keys = (selection == '*')
        ? self.selectedFields || _.keys(fields)
        : selection.split(',');

      //Add them
      _.each(keys, function(key) {
        var field = fields[key];

        $container.append(field.render().el);
      });
    });

    //Render fieldsets
    $form.find('[data-fieldsets]').add($form).each(function(i, el) {
      var $container = $(el),
          selection = $container.attr('data-fieldsets');

      if (_.isUndefined(selection)) return;

      _.each(self.fieldsets, function(fieldset) {
        $container.append(fieldset.render().el);
      });
    });

    //Set the main element
    this.setElement($form);

    //Set class
    $form.addClass(this.className);

    //Set attributes
    if (this.attributes) {
      $form.attr(this.attributes)
    }

    return this;
  },

  /**
   * Validate the data
   *
   * @return {Object}       Validation errors
   */
  validate: function(options) {
    var self = this,
        fields = this.fields,
        model = this.model,
        errors = {};

    options = options || {};

    //Collect errors from schema validation
    _.each(fields, function(field) {
      var error = field.validate();
      if (error) {
        errors[field.key] = error;
      }
    });

    //Get errors from default Backbone model validator
    if (!options.skipModelValidate && model && model.validate) {
      var modelErrors = model.validate(this.getValue());

      if (modelErrors) {
        var isDictionary = _.isObject(modelErrors) && !_.isArray(modelErrors);

        //If errors are not in object form then just store on the error object
        if (!isDictionary) {
          errors._others = errors._others || [];
          errors._others.push(modelErrors);
        }

        //Merge programmatic errors (requires model.validate() to return an object e.g. { fieldKey: 'error' })
        if (isDictionary) {
          _.each(modelErrors, function(val, key) {
            //Set error on field if there isn't one already
            if (fields[key] && !errors[key]) {
              fields[key].setError(val);
              errors[key] = val;
            }

            else {
              //Otherwise add to '_others' key
              errors._others = errors._others || [];
              var tmpErr = {};
              tmpErr[key] = val;
              errors._others.push(tmpErr);
            }
          });
        }
      }
    }

    return _.isEmpty(errors) ? null : errors;
  },

  /**
   * Update the model with all latest values.
   *
   * @param {Object} [options]  Options to pass to Model#set (e.g. { silent: true })
   *
   * @return {Object}  Validation errors
   */
  commit: function(options) {
    //Validate
    options = options || {};

    var validateOptions = {
        skipModelValidate: !options.validate
    };

    var errors = this.validate(validateOptions);
    if (errors) return errors;

    //Commit
    var modelError;

    var setOptions = _.extend({
      error: function(model, e) {
        modelError = e;
      }
    }, options);

    this.model.set(this.getValue(), setOptions);

    if (modelError) return modelError;
  },

  /**
   * Commit a single nested Object section. Normalization callbacks and
   * validation run on a private candidate; nothing is published until they all
   * succeed, and any effective change while waiting cancels the attempt.
   *
   * @param {String} path   Full dot-separated path of an Object field
   *
   * @return {Promise} {status:'committed', value} |
   *                   {status:'invalid', errors} |
   *                   {status:'cancelled'}
   */
  commitSection: function(path) {
    if (this._sectionCommit) throw sectionTypeError('A section commit is already in progress');

    var model = this.model;
    if (!model || !_.isFunction(model.get) || !_.isFunction(model.set)) {
      throw sectionTypeError('commitSection requires a Backbone.Model');
    }

    var self = this,
        rootSegments = sectionParsePath(path, 'Section path'),
        target = sectionResolveField(this, rootSegments, 'Section');

    if (!sectionIsObjectEditor(target.editor)) {
      throw sectionTypeError("Section path is not an Object: '" + path + "'");
    }

    var sectionForm = target.editor.nestedForm,
        subSchema = target.editor.schema.subSchema,
        leaves = {},
        leafKeys = [];

    //Validate the configuration before running any callback.
    _.each(_.keys(subSchema), function(key) {
      var schema = subSchema[key];
      if (key.indexOf('.') !== -1) throw sectionTypeError("Field key must not contain a dot: '" + key + "'");
      if (_.isString(schema)) schema = {type: schema};
      if (!schema || typeof schema !== 'object') return;
      if (_.isString(schema.type) && schema.type === 'Object') {
        throw sectionTypeError("Nested Object fields are not supported in sections: '" + key + "'");
      }
      var meta = {
        key: key,
        schema: schema,
        dependsOn: schema.dependsOn,
        when: schema.when,
        prepare: schema.prepare,
        hasWhen: schema.when !== undefined,
        hasPrepare: schema.prepare !== undefined
      };
      if (meta.dependsOn !== undefined) {
        if (!_.isArray(meta.dependsOn)) throw sectionTypeError("dependsOn for '" + key + "' must be an array");
        meta.dependsOn = meta.dependsOn.slice();
        _.each(meta.dependsOn, function(dep) {
          sectionParsePath(dep, "Dependency for '" + key + "'");
        });
        if (_.uniq(meta.dependsOn).length !== meta.dependsOn.length) {
          throw sectionTypeError("Duplicate dependency for '" + key + "'");
        }
      }
      if (meta.hasWhen && !_.isFunction(schema.when)) throw sectionTypeError("when for '" + key + "' must be a function");
      if (meta.hasPrepare && !_.isFunction(schema.prepare)) throw sectionTypeError("prepare for '" + key + "' must be a function");
      leaves[key] = meta;
      leafKeys.push(key);
    });

    var inSectionDeps = {},
        externalDeps = {};

    _.each(leafKeys, function(key) {
      var meta = leaves[key],
          local = [];
      inSectionDeps[key] = local;
      _.each(meta.dependsOn || [], function(dep) {
        var localKey = localLeafKey(rootSegments, leaves, dep);
        if (localKey !== null) {
          if (localKey === key) throw sectionTypeError("Field '" + key + "' cannot depend on itself");
          local.push(localKey);
          return;
        }
        var resolved = sectionResolveField(self, dep.split('.'), "Dependency for '" + key + "'");
        if (sectionIsObjectEditor(resolved.editor)) throw sectionTypeError("Dependency must be a scalar leaf: '" + dep + "'");
        if (resolved.form === sectionForm) throw sectionTypeError("Dependency must be a direct leaf of the section: '" + dep + "'");
        var depSchema = resolved.field.schema || {};
        if (depSchema.when !== undefined || depSchema.prepare !== undefined) {
          throw sectionTypeError("External dependency must not define when/prepare: '" + dep + "'");
        }
        externalDeps[dep.split('.').join('.')] = {segments: dep.split('.'), field: resolved.field};
      });
    });

    //Cycle detection and dependency-order execution.
    var visitState = {},
        executionOrder = [],
        visit = function(key) {
          if (visitState[key] === 1) throw sectionTypeError('Dependency cycle detected in section: ' + path);
          if (visitState[key] === 2) return;
          visitState[key] = 1;
          _.each(inSectionDeps[key], visit);
          visitState[key] = 2;
          executionOrder.push(key);
        };
    _.each(leafKeys, visit);

    var modelSnapshot = sectionGetModelValue(model, rootSegments),
        draftSnapshot = sectionClone(sectionForm.getValue()),
        externalSnapshot = {};
    _.each(externalDeps, function(dep, depPath) {
      externalSnapshot[depPath] = sectionClone(dep.field.getValue());
    });

    var state = {
      rootSegments: rootSegments,
      path: path,
      rootForm: self,
      target: target,
      sectionForm: sectionForm,
      leaves: leaves,
      leafKeys: leafKeys,
      inSectionDeps: inSectionDeps,
      executionOrder: executionOrder,
      externalDeps: externalDeps,
      externalSnapshot: externalSnapshot,
      modelSnapshot: modelSnapshot,
      draftSnapshot: draftSnapshot,
      modelBaseline: sectionClone(modelSnapshot),
      editorBaseline: sectionClone(draftSnapshot),
      externalBaseline: sectionClone(externalSnapshot),
      working: null,
      participate: {},
      failedPrepare: {},
      projection: null,
      settled: false,
      cancelled: false,
      publishing: false,
      cleanup: []
    };

    var resolve,
        reject,
        promise = new Promise(function(r, j) { resolve = r; reject = j; });
    state.promise = promise;

    var owner = {
      path: path,
      check: function() { check(); },
      cancel: function() { finish('cancelled'); },
      checkSetValue: function(form, data) {
        if (state.settled || state.publishing) return;
        if (form === sectionForm) return check();
        //Only keys touching the target section or a read external dependency matter.
        var watched = [rootSegments[0]];
        _.each(state.externalDeps, function(dep) { watched.push(dep.segments[0]); });
        for (var key in data) {
          if (_.indexOf(watched, key) !== -1) return check();
        }
      }
    };

    var finish = function(status, payload) {
      if (state.settled) return;
      state.settled = true;
      state.cancelled = (status === 'cancelled');
      while (state.cleanup.length) state.cleanup.pop()();
      if (sectionForm._sectionOwner === owner) sectionForm._sectionOwner = null;
      if (self._sectionCommit === owner) self._sectionCommit = null;
      if (status === 'cancelled') resolve({status: 'cancelled'});
      else if (status === 'invalid') resolve({status: 'invalid', errors: payload});
      else resolve({status: 'committed', value: payload});
      resolve = null;
    };

    //Compare live values with the baselines; any effective difference cancels.
    var check = function() {
      if (state.settled || state.publishing) return;
      if (state.target.field.editor !== state.target.editor) return finish('cancelled');
      if (sectionForm.fields !== state.target.editor.nestedForm.fields) return finish('cancelled');
      if (!_.isEqual(sectionGetModelValue(model, rootSegments), state.modelBaseline)) return finish('cancelled');
      if (!_.isEqual(sectionClone(sectionForm.getValue()), state.editorBaseline)) return finish('cancelled');
      var changed = false;
      _.each(state.externalDeps, function(dep, depPath) {
        //Re-resolve each time: a re-rendered ancestor can replace the editor.
        var resolved;
        try {
          resolved = sectionResolveField(state.rootForm, dep.segments, "Dependency");
        } catch (error) {
          changed = true;
          return;
        }
        if (!_.isEqual(sectionClone(resolved.field.getValue()), state.externalBaseline[depPath])) changed = true;
      });
      if (changed) finish('cancelled');
    };
    state.check = check;

    self._sectionCommit = owner;
    sectionForm._sectionOwner = owner;

    //Track effective changes on the model, the section form and every relevant editor.
    var modelHandler = function() { check(); };
    model.on('change', modelHandler);
    state.cleanup.push(function() {
      model.off('change', modelHandler);
      //Restore the baseline so late inner changes do not keep tripping checks.
      if (state.settled && !state.cancelled) state.editorBaseline = sectionClone(sectionForm.getValue());
    });

    var formHandler = function() { check(); };
    sectionForm.on('change', formHandler);
    state.cleanup.push(function() { sectionForm.off('change', formHandler); });

    var patchRemove = function(view) {
      if (!view || !_.isFunction(view.remove)) return;
      var original = view.remove;
      view.remove = function() {
        var result = original.apply(this, arguments);
        finish('cancelled');
        return result;
      };
      state.cleanup.push(function() {
        if (view.remove === original) return;
        view.remove = original;
      });
    };
    patchRemove(sectionForm);
    patchRemove(state.target.field);
    patchRemove(state.target.editor);

    var patchRender = function(view) {
      if (!view || !_.isFunction(view.render)) return;
      var original = view.render;
      view.render = function() {
        var result = original.apply(this, arguments);
        check();
        return result;
      };
      state.cleanup.push(function() {
        if (view.render === original) return;
        view.render = original;
      });
    };
    patchRender(state.target.editor);

    if (_.isFunction(sectionForm.setValue)) {
      var originalSetValue = sectionForm.setValue;
      sectionForm.setValue = function() {
        var result = originalSetValue.apply(this, arguments);
        check();
        return result;
      };
      state.cleanup.push(function() { sectionForm.setValue = originalSetValue; });
    }

    var watchEditor = function(editor) {
      if (!editor) return;
      var handler = function() { check(); };
      editor.on('change', handler);
      state.cleanup.push(function() { editor.off('change', handler); });
      if (_.isFunction(editor.setValue)) {
        var original = editor.setValue;
        editor.setValue = function() {
          var result = original.apply(this, arguments);
          check();
          return result;
        };
        state.cleanup.push(function() { editor.setValue = original; });
      }
    };
    watchEditor(state.target.editor);
    _.each(state.externalDeps, function(dep) {
      watchEditor(dep.field.editor);
      //Watch ancestor Object editors so re-rendering them cancels the attempt.
      var ancestorForm = self, i;
      for (i = 0; i < dep.segments.length - 1; i++) {
        var ancestorField = ancestorForm.fields && ancestorForm.fields[dep.segments[i]];
        if (!ancestorField) break;
        watchEditor(ancestorField.editor);
        ancestorForm = ancestorField.editor.nestedForm;
        if (!ancestorForm) break;
      }
    });
    _.each(state.leafKeys, function(key) {
      var field = sectionForm.fields[key];
      if (field && field.editor) watchEditor(field.editor);
    });

    //Run callbacks on a microtask so concurrent calls observe the guard.
    Promise.resolve().then(function() {
      return self._runSectionCallbacks(state);
    }).then(function(result) {
      if (state.settled) return;
      if (result && result.cancelled) return finish('cancelled');
      if (result && result.errors) {
        self._showSectionResult(state, result);
        return finish('invalid', result.errors);
      }
      state.publishing = true;
      try {
        state.projection = self._publishSection(state, result.projection);
      } finally {
        state.publishing = false;
      }
      finish('committed', state.projection);
    }).catch(function(error) {
      if (state.settled) return;
      if (error && error.sectionConfig) {
        //Misuse surfaced while running callbacks: reject without publishing.
        state.settled = true;
        while (state.cleanup.length) state.cleanup.pop()();
        if (sectionForm._sectionOwner === owner) sectionForm._sectionOwner = null;
        if (self._sectionCommit === owner) self._sectionCommit = null;
        reject(error);
        return;
      }
      finish('cancelled');
    });

    return promise;
  },

  /**
   * Runs normalization callbacks on the private candidate, then validation.
   */
  _runSectionCallbacks: function(state) {
    var self = this,
        leaves = state.leaves,
        working = sectionClone(state.draftSnapshot),
        participate = state.participate,
        prepareErrors = {};

    state.working = working;

    //Read access is restricted to dependencies declared by the calling field.
    var makeRead = function(key) {
      var meta = leaves[key];
      return function(depPath) {
        if (!_.isString(depPath)) throw sectionTypeError('read(path) must be called with a string');
        if (_.indexOf(meta.dependsOn || [], depPath) === -1) {
          throw sectionTypeError("Field '" + key + "' may not read undeclared dependency '" + depPath + "'");
        }
        return readSectionDependency(state, depPath, key);
      };
    };

    var runField = function(key) {
      var meta = leaves[key],
          depOk = true;

      //Any in-section dependency not participating (or failing) excludes this field.
      _.each(state.inSectionDeps[key] || [], function(depKey) {
        if (participate[depKey] !== true || state.failedPrepare[depKey]) depOk = false;
      });
      if (!depOk) {
        participate[key] = false;
        return Promise.resolve();
      }

      if (meta.hasWhen) {
        var condition;
        try {
          condition = meta.when(makeRead(key));
        } catch (error) {
          if (error && error.sectionConfig) throw error;
          state.failedPrepare[key] = true;
          prepareErrors[state.rootSegments.concat(key).join('.')] = sectionPrepareError(error);
          return Promise.resolve();
        }
        if (isPromiseLike(condition)) throw sectionTypeError("when for '" + key + "' must return a boolean synchronously");
        if (!condition) {
          participate[key] = false;
          return Promise.resolve();
        }
      }

      participate[key] = true;
      var current = sectionClone(working[key]);

      if (!meta.hasPrepare) {
        working[key] = current;
        return Promise.resolve();
      }

      var prepared;
      try {
        prepared = meta.prepare(current, makeRead(key));
      } catch (error) {
        if (error && error.sectionConfig) throw error;
        state.failedPrepare[key] = true;
        prepareErrors[state.rootSegments.concat(key).join('.')] = sectionPrepareError(error);
        return Promise.resolve();
      }

      if (!isPromiseLike(prepared)) {
        working[key] = sectionClone(prepared);
        return Promise.resolve();
      }

      //Do not advance to dependents until this value is normalized.
      return Promise.resolve(prepared).then(function(resolved) {
        if (state.settled) return;
        working[key] = sectionClone(resolved);
      }, function(error) {
        if (state.settled) return;
        state.failedPrepare[key] = true;
        prepareErrors[state.rootSegments.concat(key).join('.')] = sectionPrepareError(error);
      });
    };

    var runQueue = function(index) {
      if (state.settled || state.cancelled) return Promise.resolve();
      if (index >= state.executionOrder.length) return Promise.resolve();
      return Promise.resolve(runField(state.executionOrder[index])).then(function() {
        if (state.settled || state.cancelled) return;
        return runQueue(index + 1);
      });
    };

    return runQueue(0).then(function() {
      if (state.settled || state.cancelled) return {cancelled: true};
      if (_.keys(prepareErrors).length) {
        return {errors: prepareErrors, projection: buildSectionProjection(state)};
      }

      //Validate participating leaves in dependency order.
      var invalid = [];
      var validateNext = function(index) {
        if (state.settled || state.cancelled) return Promise.resolve();
        if (index >= state.executionOrder.length) return Promise.resolve();
        var key = state.executionOrder[index];
        if (participate[key] !== true) return validateNext(index + 1);
        return self._validateSectionLeaf(state, key, working[key]).then(function(error) {
          if (state.settled) return;
          if (error) invalid.push({key: key, error: error});
          return validateNext(index + 1);
        });
      };
      return validateNext(0).then(function() {
        if (state.settled || state.cancelled) return {cancelled: true};
        var projection = buildSectionProjection(state);
        if (invalid.length) {
          var errors = {};
          _.each(invalid, function(item) {
            errors[state.rootSegments.concat(item.key).join('.')] = item.error;
          });
          return {errors: errors, projection: projection, invalid: true};
        }
        return {errors: null, projection: projection};
      });
    });
  },

  /**
   * Validate one participating leaf. Validators receive an independent root
   * object containing this section's normalized projection.
   */
  _validateSectionLeaf: function(state, key, value) {
    var field = state.sectionForm.fields[key],
        schema = field.schema,
        validators = (schema.validators !== undefined) ? schema.validators : field.editor.validators;

    if (!validators) return Promise.resolve(null);

    var root = this.getValue();
    sectionSetObjectPath(root, state.rootSegments, buildSectionProjection(state), 0);

    var list = [].concat(validators);
    var chain = function(index) {
      if (index >= list.length) return Promise.resolve(null);
      var fn = field.editor.getValidator(list[index]),
          result;
      try {
        result = fn(value, root);
      } catch (error) {
        return Promise.reject(error);
      }
      return Promise.resolve(result).then(function(error) {
        if (error) return sectionNormalizeError(error);
        return chain(index + 1);
      }, function(error) {
        return sectionNormalizeError(error);
      });
    };
    return chain(0);
  },

  /**
   * Publish a complete successful result with a single model change.
   */
  _publishSection: function(state, projection) {
    var model = this.model,
        rootSegments = state.rootSegments,
        sectionForm = state.sectionForm,
        participate = state.participate;

    //Write normalized values back to participating editors, clearing stale errors.
    _.each(state.leafKeys, function(key) {
      var field = sectionForm.fields[key];
      if (!field) return;
      if (participate[key] === true) field.setValue(sectionClone(state.working[key]));
      field.clearError && field.clearError();
    });

    //Apply visibility and disabled state in one pass.
    applySectionVisibility(state);

    //One write; a nested path merges into the existing parent object.
    var attrs = {};
    if (rootSegments.length === 1) {
      attrs[rootSegments[0]] = sectionClone(projection);
    } else {
      var parentSegments = rootSegments.slice(0, -1),
          parentValue = sectionClone(sectionGetModelValue(model, parentSegments));
      if (!sectionIsPlainObject(parentValue)) parentValue = {};
      sectionSetObjectPath(parentValue, [rootSegments[rootSegments.length - 1]], sectionClone(projection), 0);
      attrs[parentSegments[0]] = parentValue;
    }
    model.set(attrs);

    return sectionClone(projection);
  },

  /**
   * Shows and enables participating leaves, hides and disables the rest.
   */
  _showSectionResult: function(state, result) {
    var sectionForm = state.sectionForm,
        errors = result.errors || {};

    _.each(state.leafKeys, function(key) {
      var field = sectionForm.fields[key];
      if (field) field.clearError && field.clearError();
    });

    applySectionVisibility(state);

    //Visible errors: every failed field is shown and enabled.
    _.each(_.keys(errors), function(fullPath) {
      var leafKey = fullPath.split('.').pop(),
          field = sectionForm.fields[leafKey];
      if (!field) return;
      field.show && field.show();
      field.enable && field.enable();
      var message = (errors[fullPath] && errors[fullPath].message) || errors[fullPath];
      field.setError(message);
    });
  },



  /**
   * Get all the field values as an object.
   * Use this method when passing data instead of objects
   *
   * @param {String} [key]    Specific field value to get
   */
  getValue: function(key) {
    //Return only given key if specified
    if (key) return this.fields[key].getValue();

    //Otherwise return entire form
    var values = {};
    _.each(this.fields, function(field) {
      values[field.key] = field.getValue();
    });

    return values;
  },

  /**
   * Update field values, referenced by key
   *
   * @param {Object|String} key     New values to set, or property to set
   * @param val                     Value to set
   */
  setValue: function(prop, val) {
    var data = {};
    if (typeof prop === 'string') {
      data[prop] = val;
    } else {
      data = prop;
    }

    //Notify an in-flight section commit so it can cancel if this touches it.
    if (this._sectionCommit) this._sectionCommit.checkSetValue(this, data);
    if (this._sectionOwner) this._sectionOwner.checkSetValue(this, data);

    var key;
    for (key in this.schema) {
      if (data[key] !== undefined) {
        this.fields[key].setValue(data[key]);
      }
    }
  },

  /**
   * Returns the editor for a given field key
   *
   * @param {String} key
   *
   * @return {Editor}
   */
  getEditor: function(key) {
    var field = this.fields[key];
    if (!field) throw new Error('Field not found: '+key);

    return field.editor;
  },

  /**
   * Gives the first editor in the form focus
   */
  focus: function() {
    if (this.hasFocus) return;

    //Get the first field
    var fieldset = this.fieldsets[0],
        field = fieldset.getFieldAt(0);

    if (!field) return;

    //Set focus
    field.editor.focus();
  },

  /**
   * Removes focus from the currently focused editor
   */
  blur: function() {
    if (!this.hasFocus) return;

    var focusedField = _.find(this.fields, function(field) {
      return field.editor.hasFocus;
    });

    if (focusedField) focusedField.editor.blur();
  },

  /**
   * Manages the hasFocus property
   *
   * @param {String} event
   */
  trigger: function(event) {
    if (event === 'focus') {
      this.hasFocus = true;
    }
    else if (event === 'blur') {
      this.hasFocus = false;
    }

    return Backbone.View.prototype.trigger.apply(this, arguments);
  },

  /**
   * Override default remove function in order to remove embedded views
   *
   * TODO: If editors are included directly with data-editors="x", they need to be removed
   * May be best to use XView to manage adding/removing views
   */
  remove: function() {
    if (this._sectionCommit) this._sectionCommit.cancel();
    if (this._sectionOwner) this._sectionOwner.cancel();

    _.each(this.fieldsets, function(fieldset) {
      fieldset.remove();
    });

    _.each(this.fields, function(field) {
      field.remove();
    });

    return Backbone.View.prototype.remove.apply(this, arguments);
  }

}, {
    editors: {}

});

//Statics to add on after Form is declared
Form.templateSettings = {
    evaluate: /<%([\s\S]+?)%>/g,
    interpolate: /<%=([\s\S]+?)%>/g,
    escape: /<%-([\s\S]+?)%>/g
};

Form.template = _.template('\
    <form>\
     <div data-fieldsets></div>\
      <% if (submitButton) { %>\
        <button type="submit"><%= submitButton %></button>\
      <% } %>\
    </form>\
  ', null, Form.templateSettings);
