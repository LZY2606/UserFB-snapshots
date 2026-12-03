// Tests for Form#commitSection: dependency-aware, cancellable section saves.

function Deferred() {
  var self = this;
  this.promise = new Promise(function(resolve, reject) {
    self.resolve = resolve;
    self.reject = reject;
  });
}

function flush() {
  return new Promise(function(resolve) { setTimeout(resolve, 0); });
}

function isVisible(field) {
  var el = field.$el[0];
  if (!el) return false;
  if (el.style && el.style.display === 'none') return false;
  var $node = field.$el;
  while ($node && $node.length) {
    var node = $node[0];
    if (node.style && node.style.display === 'none') return false;
    $node = $node.parent();
  }
  return true;
}

function isTypeError(error) {
  return !!error && error.name === 'TypeError' && typeof error.message === 'string';
}

function isDisabled(field) {
  var $input = field.editor.$el;
  if ($input.is('input,textarea,select')) return $input.prop('disabled') === true;
  return field.$('input,textarea,select').filter(function() {
    return this.disabled;
  }).length > 0;
}

function makeAddressSchema(callbacks) {
  callbacks = callbacks || {};
  return {
    country: {
      type: 'Text',
      prepare: callbacks.country || function(value) {
        return value === 'uk' ? 'GB' : value;
      }
    },
    taxCode: {
      type: 'Text',
      dependsOn: ['shipping.country'],
      when: callbacks.whenTax || function(read) { return read('shipping.country') === 'GB'; },
      prepare: callbacks.prepareTax || function(value, read) { return read('shipping.country') + ':' + (value || ''); }
    },
    postcode: {
      type: 'Text',
      dependsOn: ['shipping.country'],
      validators: ['required'],
      prepare: callbacks.preparePostcode || function(value, read) {
        return read('shipping.country') + '|' + (value || '').toUpperCase();
      }
    }
  };
}

function createForm(create, options) {
  return create(options);
}

function sectionEditor(form, path) {
  var segments = path.split('.');
  var current = form;
  for (var i = 0; i < segments.length - 1; i++) {
    current = current.fields[segments[i]].editor.nestedForm;
  }
  return current.fields[segments[segments.length - 1]].editor;
}

function sectionFields(form, path) {
  return sectionEditor(form, path).nestedForm.fields;
}

var _Backbone = null;

function scenario(create, overrides, callbacks) {
  var attrs = overrides || {};
  var model = new _Backbone.Model({
    shipping: {country: attrs.country || 'uk', taxCode: attrs.taxCode || 'OLD', postcode: attrs.postcode || 'sw1a'},
    billing: {reference: 'saved'}
  });
  var schema = {
    shipping: {type: 'Object', subSchema: makeAddressSchema(callbacks)},
    billing: {type: 'Object', subSchema: {reference: {type: 'Text', validators: ['required']}}}
  };
  var form = createForm(create, {model: model, schema: schema});
  var fields = sectionFields(form, 'shipping');
  if (attrs.country !== undefined) fields.country.setValue(attrs.country);
  if (attrs.taxCode !== undefined) fields.taxCode.setValue(attrs.taxCode);
  if (attrs.postcode !== undefined) fields.postcode.setValue(attrs.postcode);
  return {model: model, form: form, fields: fields};
}

const cases = [
  {
    group: 'plan',
    name: 'normalizes uk to GB, enables taxCode, and only then prepares postcode',
    async run({assert, create, Backbone}) {
      var events = [];
      var countryGate = new Deferred();
      var taxGate = new Deferred();
      var postcodeGate = new Deferred();

      var ctx = scenario(create, {}, {
        country: function(value) {
          events.push('country:start');
          return countryGate.promise;
        },
        whenTax: function(read) {
          events.push('tax:when:' + read('shipping.country'));
          return read('shipping.country') === 'GB';
        },
        prepareTax: function(value, read) {
          events.push('tax:prepare:' + read('shipping.country'));
          //Reject if launched before country normalization finished.
          if (read('shipping.country') !== 'GB') return Promise.reject(new Error('premature tax prepare'));
          return taxGate.promise;
        },
        preparePostcode: function(value, read) {
          events.push('postcode:prepare:' + read('shipping.country'));
          if (read('shipping.country') !== 'GB') return Promise.reject(new Error('premature postcode prepare'));
          return postcodeGate.promise;
        }
      });

      var pending = ctx.form.commitSection('shipping');
      await flush();

      //Nothing has started yet: country is the first dependency and it is async.
      assert.deepEqual(events, ['country:start'], 'only country started');
      assert.equal(ctx.fields.taxCode.editor.$el.val(), 'OLD', 'editor draft untouched while pending');
      assert.equal(ctx.fields.postcode.editor.$el.val(), 'sw1a', 'postcode draft untouched while pending');

      countryGate.resolve('GB');
      await flush();

      assert.ok(events.indexOf('tax:when:GB') !== -1, 'when saw normalized GB');
      assert.ok(events.indexOf('tax:prepare:GB') !== -1, 'tax prepare started after country');
      assert.ok(events.indexOf('postcode:prepare:GB') === -1, 'postcode waited for tax');
      assert.equal(ctx.fields.country.editor.$el.val(), 'uk', 'country draft not published mid-flight');

      taxGate.resolve('GB:OLD');
      await flush();
      assert.ok(events.indexOf('postcode:prepare:GB') !== -1, 'postcode starts after tax');

      postcodeGate.resolve('GB|SW1A');
      var result = await pending;

      assert.equal(result.status, 'committed', 'status committed');
      assert.deepEqual(result.value, {country: 'GB', taxCode: 'GB:OLD', postcode: 'GB|SW1A'}, 'projection value');
      assert.equal(ctx.model.get('shipping').country, 'GB', 'model normalized country');
      assert.equal(ctx.model.get('shipping').taxCode, 'GB:OLD', 'model tax code');
      assert.equal(ctx.model.get('shipping').postcode, 'GB|SW1A', 'model postcode');
      assert.equal(ctx.fields.country.editor.$el.val(), 'GB', 'editor country written back');
      assert.ok(isVisible(ctx.fields.taxCode), 'tax field visible');
      assert.ok(!isDisabled(ctx.fields.taxCode), 'tax field enabled');
      ctx.form.remove();
    }
  },
  {
    group: 'plan',
    name: 'hides non-participating fields, preserves drafts, and prunes them from the projection',
    async run({assert, create, Backbone}) {
      var ctx = scenario(create, {country: 'de', taxCode: 'KEEP-ME'}, {
        prepareTax: function() { return 'SHOULD-NOT-RUN'; }
      });

      var result = await ctx.form.commitSection('shipping');
      assert.equal(result.status, 'committed');
      assert.deepEqual(result.value, {country: 'de', postcode: 'de|SW1A'}, 'taxCode pruned from projection');
      assert.equal(ctx.model.get('shipping').taxCode, undefined, 'model has no taxCode');
      assert.ok(!ctx.model.get('shipping').hasOwnProperty('taxCode'), 'taxCode absent');
      assert.ok(!isVisible(ctx.fields.taxCode), 'tax editor hidden');
      assert.ok(isDisabled(ctx.fields.taxCode), 'tax editor disabled');
      assert.equal(ctx.fields.taxCode.editor.$el.val(), 'KEEP-ME', 'hidden draft preserved');
      assert.ok(!isVisible(ctx.fields.taxCode), 'DOM hidden');
      ctx.form.remove();
    }
  },
  {
    group: 'plan',
    name: 'reads external plain leaves as snapshots without running their callbacks',
    async run({assert, create, Backbone}) {
      var externalPrepareCalls = 0;
      var model = new Backbone.Model({shipping: {country: 'uk', postcode: 'sw1a'}, settings: {region: 'EU'}});
      var form = createForm(create, {
        model: model,
        schema: {
          settings: {type: 'Object', subSchema: {region: {type: 'Text'}}},
          shipping: {
            type: 'Object',
            subSchema: {
              country: {type: 'Text', prepare: function(v) { return v === 'uk' ? 'GB' : v; }},
              postcode: {
                type: 'Text',
                dependsOn: ['shipping.country', 'settings.region'],
                prepare: function(value, read) {
                  return read('settings.region') + ':' + read('shipping.country') + ':' + value;
                }
              }
            }
          }
        }
      });
      var result = await form.commitSection('shipping');
      assert.equal(result.status, 'committed');
      assert.equal(result.value.postcode, 'EU:GB:sw1a', 'external snapshot read');
      assert.equal(model.get('settings').region, 'EU', 'external value unchanged');
      assert.equal(model.get('shipping').country, 'GB');
      form.remove();
    }
  },
  {
    group: 'commit',
    name: 'publishes one model change with a complete value and no stale errors',
    async run({assert, create, Backbone}) {
      var ctx = scenario(create, {});
      var changes = [];
      ctx.model.on('change', function(model) {
        changes.push(JSON.parse(JSON.stringify(model.toJSON())));
      });

      var result = await ctx.form.commitSection('shipping');
      assert.equal(result.status, 'committed');
      assert.equal(changes.length, 1, 'exactly one model change');
      assert.deepEqual(changes[0].shipping, {country: 'GB', taxCode: 'GB:OLD', postcode: 'GB|SW1A'}, 'listener saw complete result');
      assert.deepEqual(changes[0].billing, {reference: 'saved'}, 'other model branches untouched');

      //The result value must be independent from model and editors.
      result.value.country = 'TAMPERED';
      assert.equal(ctx.model.get('shipping').country, 'GB', 'result projection independent');
      assert.equal(ctx.fields.country.editor.$el.val(), 'GB', 'editor independent');
      ctx.form.remove();
    }
  },
  {
    group: 'commit',
    name: 'reports prepare rejection at the full path without writing anything',
    async run({assert, create, Backbone}) {
      var ctx = scenario(create, {});
      var before = JSON.parse(JSON.stringify(ctx.model.toJSON()));
      var failure = new Deferred();
      var attempts = 0;
      var ctx2 = scenario(create, {}, {
        prepareTax: function(value, read) {
          attempts++;
          return attempts === 1 ? failure.promise : read('shipping.country') + ':' + value;
        }
      });
      var before2 = JSON.parse(JSON.stringify(ctx2.model.toJSON()));

      var pending = ctx2.form.commitSection('shipping');
      await flush();
      failure.reject(new Error('boom'));
      var result = await pending;

      assert.equal(result.status, 'invalid', 'invalid status');
      assert.deepEqual(result.errors['shipping.taxCode'], {type: 'prepare', message: 'boom'}, 'prepare error at full path');
      assert.deepEqual(JSON.parse(JSON.stringify(ctx2.model.toJSON())), before2, 'model unchanged');
      assert.equal(ctx2.fields.country.editor.$el.val(), 'uk', 'no normalized draft left behind');
      assert.equal(ctx2.fields.taxCode.editor.$el.val(), 'OLD', 'draft intact');
      assert.ok(ctx2.fields.taxCode.$('[data-error]').text().indexOf('boom') !== -1, 'error visible on field');

      //A later retry with a different draft succeeds.
      var retry = await ctx2.form.commitSection('shipping');
      assert.equal(retry.status, 'committed', 'retry succeeds after prepare failure');
      assert.equal(ctx2.model.get('shipping').country, 'GB', 'retry normalized country');
      assert.equal(retry.value.taxCode, 'GB:OLD', 'retry prepared from original draft');
      ctx.form.remove();
      ctx2.form.remove();
    }
  },
  {
    group: 'commit',
    name: 'validators run on the prepared candidate with a private root and async support',
    async run({assert, create, Backbone}) {
      var validatorArgs = [];
      var model = new Backbone.Model({shipping: {country: 'uk', postcode: 'sw1a', taxCode: 'OLD'}, billing: {reference: ''}});
      var form = createForm(create, {
        model: model,
        schema: {
          shipping: {
            type: 'Object',
            subSchema: {
              country: {type: 'Text', prepare: function(v) { return v === 'uk' ? 'GB' : v; }},
              taxCode: {
                type: 'Text',
                dependsOn: ['shipping.country'],
                when: function(read) { return read('shipping.country') === 'GB'; },
                validators: [function(value, root) {
                  validatorArgs.push(root);
                  return new Promise(function(resolve) {
                    resolve(value === 'yes' ? null : {type: 'custom', message: 'tax code must be yes'});
                  });
                }]
              }
            }
          },
          billing: {type: 'Object', subSchema: {reference: {type: 'Text', validators: ['required']}}}
        }
      });
      var fields = sectionFields(form, 'shipping');
      fields.taxCode.setValue('nope');

      var result = await form.commitSection('shipping');
      assert.equal(result.status, 'invalid', 'invalid');
      assert.deepEqual(result.errors['shipping.taxCode'], {type: 'custom', message: 'tax code must be yes'}, 'async validator error at full path');
      assert.equal(validatorArgs.length, 1, 'validator called once');
      assert.equal(validatorArgs[0].shipping.country, 'GB', 'validator saw normalized projection');
      assert.equal(model.get('shipping').country, 'uk', 'model unchanged on failure');

      //Empty required in another section does not block this section save.
      assert.equal(result.errors['billing.reference'], undefined, 'outer errors absent');
      fields.taxCode.setValue('yes');
      var ok = await form.commitSection('shipping');
      assert.equal(ok.status, 'committed');
      assert.equal(model.get('shipping').country, 'GB');
      form.remove();
    }
  },
  {
    group: 'cancel',
    name: 'cancels when the section value changes while waiting and allows a retry',
    async run({assert, create, Backbone}) {
      var gate = new Deferred();
      var rejectGate = new Deferred();
      var countryCalls = 0;
      var ctx = scenario(create, {}, {
        country: function(value) {
          countryCalls++;
          return countryCalls === 1 ? gate.promise : (value === 'uk' ? 'GB' : value);
        }
      });

      var pending = ctx.form.commitSection('shipping');
      await flush();
      ctx.fields.country.setValue('fr');
      var result = await pending;
      assert.equal(result.status, 'cancelled', 'cancelled status');
      assert.equal(ctx.model.get('shipping').country, 'uk', 'model unchanged');
      assert.equal(ctx.fields.country.editor.$el.val(), 'fr', 'new draft kept');

      //Late resolution must not publish anything.
      gate.resolve('LATE-GB');
      await flush();
      assert.equal(ctx.model.get('shipping').country, 'uk', 'late result ignored');
      assert.equal(ctx.fields.taxCode.$('[data-error]').text(), '', 'no error from stale promise');

      countryCalls = 1;
      ctx.fields.country.setValue('de');
      var retry = await ctx.form.commitSection('shipping');
      assert.equal(retry.status, 'committed', 'retry succeeds');
      assert.equal(retry.value.country, 'de', 'retry used new draft');
      assert.equal(ctx.model.get('shipping').country, 'de');
      ctx.form.remove();
    }
  },
  {
    group: 'cancel',
    name: 'cancels on a changed external dependency but not on unrelated edits',
    async run({assert, create, Backbone}) {
      var gate = new Deferred();
      var model = new Backbone.Model({shipping: {country: 'uk'}, region: 'EU', billing: {name: 'x'}});
      var countryPrepare = function(v) { return gate.promise; };
      var form = createForm(create, {
        model: model,
        schema: {
          region: {type: 'Text'},
          billing: {type: 'Object', subSchema: {name: {type: 'Text'}}},
          shipping: {
            type: 'Object',
            subSchema: {
              country: {type: 'Text', prepare: countryPrepare},
              postcode: {
                type: 'Text',
                dependsOn: ['shipping.country', 'region'],
                prepare: function(value, read) {
                  return read('region') + ':' + read('shipping.country');
                }
              }
            }
          }
        }
      });
      var pending = form.commitSection('shipping');
      await flush();

      //Unrelated edit does not cancel and does not run shipping callbacks.
      form.fields.billing.editor.nestedForm.fields.name.setValue('draft');
      await flush();
      assert.equal(model.get('billing').name, 'x', 'unrelated draft untouched');

      //The section is still waiting on country normalization.
      assert.equal(form._sectionCommit != null, true, 'commit still pending');

      //Changing the external dependency cancels.
      form.fields.region.setValue('US');
      var result = await pending;
      assert.equal(result.status, 'cancelled', 'external change cancels');
      assert.equal(model.get('shipping').country, 'uk', 'model unchanged');

      //A late resolution from the stale attempt publishes nothing.
      gate.resolve('LATE');
      await flush();
      assert.equal(model.get('shipping').country, 'uk', 'late result ignored');
      form.remove();
    }
  },
  {
    group: 'cancel',
    name: 'cancels on setValue of the section and on destroy; retries work',
    async run({assert, create, Backbone}) {
      var ctx = scenario(create, {}, {
        country: function(value) { return new Deferred().promise; }
      });
      var pending = ctx.form.commitSection('shipping');
      await flush();
      ctx.form.setValue({shipping: {country: 'fr'}});
      var result = await pending;
      assert.equal(result.status, 'cancelled', 'setValue cancels');

      var fresh = scenario(create, {}, {
        country: function(value) { return new Deferred().promise; }
      });
      var pending2 = fresh.form.commitSection('shipping');
      await flush();
      assert.equal(fresh.form._sectionCommit != null, true, 'second commit pending');
      fresh.form.remove();
      var result2 = await pending2;
      assert.equal(result2.status, 'cancelled', 'destroy cancels');
    }
  },
  {
    group: 'commit',
    name: 'rejects concurrent commits with TypeError and leaves state untouched',
    async run({assert, create, Backbone}) {
      var ctx = scenario(create, {}, {
        country: function(value) { return new Deferred().promise; }
      });
      var pending = ctx.form.commitSection('shipping');
      await flush();

      var threw = null;
      try {
        await ctx.form.commitSection('shipping');
      } catch (error) {
        threw = error;
      }
      assert.ok(isTypeError(threw), 'second concurrent call throws TypeError');
      assert.equal(ctx.model.get('shipping').country, 'uk', 'concurrent call does not write');
      ctx.form.remove();
      var first = await pending;
      assert.equal(first.status, 'cancelled', 'first cancelled by destroy');
    }
  },
  {
    group: 'plan',
    name: 'rejects broken configuration with TypeError before callbacks run',
    async run({assert, create, Backbone}) {
      var prepareCalls = 0;
      var model = new Backbone.Model({shipping: {country: 'uk'}});
      var form = createForm(create, {
        model: model,
        schema: {
          shipping: {
            type: 'Object',
            subSchema: {
              country: {type: 'Text'},
              a: {type: 'Text', dependsOn: ['shipping.country'], prepare: function() { prepareCalls++; return 'A'; }},
              b: {type: 'Text', dependsOn: ['shipping.country'], dependsOnDuplicate: true}
            }
          }
        }
      });
      var errors = [];
      for (var i = 0; i < 4; i++) {
        var path = ['shipping.a', 'shipping.b', '', 'nope.c'][i];
        var threw = null;
        try {
          await form.commitSection(path);
        } catch (error) {
          threw = error;
        }
        assert.ok(isTypeError(threw), 'TypeError for invalid path ' + path);
        errors.push({path: path, threw: true});
      }
      assert.equal(prepareCalls, 0, 'no callbacks ran');
      assert.equal(model.get('shipping').country, 'uk', 'model unchanged');

      //Duplicate dependency detection on a fresh form.
      var model2 = new Backbone.Model({shipping: {country: 'uk'}});
      var form2 = createForm(create, {
        model: model2,
        schema: {
          shipping: {
            type: 'Object',
            subSchema: {
              country: {type: 'Text'},
              a: {type: 'Text', dependsOn: ['shipping.country', 'shipping.country']}
            }
          }
        }
      });
      var threw2 = null;
      try {
        await form2.commitSection('shipping');
      } catch (error) {
        threw2 = error;
      }
      assert.ok(isTypeError(threw2), 'duplicate dependency rejected');

      //Cycle detection.
      var model3 = new Backbone.Model({shipping: {country: 'uk'}});
      var form3 = createForm(create, {
        model: model3,
        schema: {
          shipping: {
            type: 'Object',
            subSchema: {
              a: {type: 'Text', dependsOn: ['shipping.b']},
              b: {type: 'Text', dependsOn: ['shipping.a']}
            }
          }
        }
      });
      var threw3 = null;
      try {
        await form3.commitSection('shipping');
      } catch (error) {
        threw3 = error;
      }
      assert.ok(isTypeError(threw3), 'dependency cycle rejected');
      assert.equal(model3.get('shipping').country, 'uk', 'cycle attempt leaves model untouched');
      form.remove();
      form2.remove();
      form3.remove();
    }
  },
  {
    group: 'commit',
    name: 'saves a nested sub-section locally, preserving sibling content in the parent object',
    async run({assert, create, Backbone}) {
      var model = new Backbone.Model({
        account: {profile: {name: 'Ada'}, shipping: {country: 'uk', postcode: 'sw1a'}}
      });
      var form = createForm(create, {
        model: model,
        schema: {
          account: {
            type: 'Object',
            subSchema: {
              profile: {type: 'Object', subSchema: {name: {type: 'Text'}}},
              shipping: {
                type: 'Object',
                subSchema: {
                  country: {type: 'Text', prepare: function(v) { return v === 'uk' ? 'GB' : v; }},
                  postcode: {type: 'Text', validators: ['required']}
                }
              }
            }
          }
        }
      });
      var result = await form.commitSection('account.shipping');
      assert.equal(result.status, 'committed');
      assert.equal(model.get('account').shipping.country, 'GB', 'sub-section saved');
      assert.equal(model.get('account').profile.name, 'Ada', 'sibling content preserved');
      assert.equal(model.get('account').shipping.postcode, 'sw1a', 'sibling leaf preserved');
      form.remove();
    }
  },
  {
    group: 'commit',
    name: 'required failures keep drafts and leave the model untouched',
    async run({assert, create, Backbone}) {
      var ctx = scenario(create, {postcode: ''}, {
        preparePostcode: function(value) { return value; }
      });
      var before = JSON.parse(JSON.stringify(ctx.model.toJSON()));
      var changes = 0;
      ctx.model.on('change', function() { changes++; });
      var result = await ctx.form.commitSection('shipping');
      assert.equal(result.status, 'invalid');
      assert.deepEqual(result.errors['shipping.postcode'], {type: 'required', message: 'Required'}, 'required error at full path');
      assert.equal(changes, 0, 'no model change on invalid');
      assert.deepEqual(JSON.parse(JSON.stringify(ctx.model.toJSON())), before, 'model unchanged');
      assert.equal(ctx.fields.postcode.editor.$el.val(), '', 'failed draft preserved');
      assert.equal(ctx.fields.country.editor.$el.val(), 'uk', 'normalized value not leaked to editor');
      assert.ok(ctx.fields.postcode.$('[data-error]').text().indexOf('Required') !== -1, 'error shown');
      ctx.form.remove();
    }
  },
  {
    group: 'cancel',
    name: 'cancels when the target section is removed or re-rendered',
    async run({assert, create, Backbone}) {
      var ctx = scenario(create, {}, {
        country: function() { return new Deferred().promise; }
      });
      var pending = ctx.form.commitSection('shipping');
      await flush();
      assert.equal(ctx.form._sectionCommit != null, true, 'commit pending');

      //Re-rendering the section editor invalidates the old target.
      ctx.form.fields.shipping.setValue({country: 'fr', taxCode: 'x', postcode: 'y'});
      var result = await pending;
      assert.equal(result.status, 'cancelled', 're-render cancels');
      assert.equal(ctx.model.get('shipping').country, 'uk', 'model unchanged');

      //Removing the field cancels a fresh attempt too.
      var ctx2 = scenario(create, {}, {
        country: function() { return new Deferred().promise; }
      });
      var pending2 = ctx2.form.commitSection('shipping');
      await flush();
      ctx2.form.fields.shipping.remove();
      var result2 = await pending2;
      assert.equal(result2.status, 'cancelled', 'removal cancels');
      ctx2.form.remove();
    }
  },
  {
    group: 'plan',
    name: 'requires a Backbone.Model and rejects unsupported nested Object leaves',
    async run({assert, create, Backbone}) {
      var noModel = createForm(create, {schema: {shipping: {type: 'Object', subSchema: {country: {type: 'Text'}}}}});
      var threw = null;
      try {
        await noModel.commitSection('shipping');
      } catch (error) {
        threw = error;
      }
      assert.ok(isTypeError(threw), 'model-less form rejected');
      noModel.remove();

      var model = new Backbone.Model({shipping: {country: 'uk', extra: {a: 'b'}}});
      var form = createForm(create, {
        model: model,
        schema: {
          shipping: {
            type: 'Object',
            subSchema: {
              country: {type: 'Text'},
              extra: {type: 'Object', subSchema: {a: {type: 'Text'}}}
            }
          }
        }
      });
      var threw2 = null;
      try {
        await form.commitSection('shipping');
      } catch (error) {
        threw2 = error;
      }
      assert.ok(isTypeError(threw2), 'nested Object leaf rejected');
      assert.equal(model.get('shipping').country, 'uk', 'no write');
      form.remove();
    }
  },
  {
    group: 'commit',
    name: 'a rejected dependency prepare suppresses dependent fields',
    async run({assert, create, Backbone}) {
      var attempts = 0;
      var ctx = scenario(create, {}, {
        country: function() {
          attempts++;
          return attempts === 1 ? Promise.reject(new Error('no country')) : 'GB';
        },
        prepareTax: function() { attempts += 100; return 'TAX'; }
      });
      var result = await ctx.form.commitSection('shipping');
      assert.equal(result.status, 'invalid', 'dependency failure is invalid');
      assert.deepEqual(result.errors['shipping.country'], {type: 'prepare', message: 'no country'}, 'dependency error');
      assert.equal(result.errors['shipping.taxCode'], undefined, 'dependent not reported');
      assert.equal(attempts, 1, 'dependent callbacks did not run');
      assert.ok(!ctx.model.hasChanged(), 'model untouched');
      assert.ok(!isVisible(ctx.fields.taxCode), 'dependent hidden on failure');
      ctx.form.remove();
    }
  },
  {
    group: 'plan',
    name: 'isolates visibility and errors on failure without half-published state',
    async run({assert, create, Backbone}) {
      var gate = new Deferred();
      var ctx = scenario(create, {}, {
        country: function() { return gate.promise; },
        prepareTax: function() { return new Deferred().promise; }
      });
      var showedBefore = isVisible(ctx.fields.taxCode);
      assert.ok(showedBefore, 'tax initially visible');
      var pending = ctx.form.commitSection('shipping');
      await flush();
      //While waiting, the condition-driven fields must not flip yet.
      assert.equal(ctx.fields.taxCode.$('[data-error]').text(), '', 'no half-published error text');
      assert.equal(ctx.fields.taxCode.editor.$el.val(), 'OLD', 'draft untouched while waiting');
      ctx.form.remove();
      var cancelled = await pending;
      assert.equal(cancelled.status, 'cancelled', 'pending attempt cancelled by destroy');

      //A fresh attempt with a rejected prepare isolates the failure.
      var retry = scenario(create, {}, {
        prepareTax: function() { return Promise.reject(new Error('late tax failure')); }
      });
      var failed = await retry.form.commitSection('shipping');
      assert.equal(failed.status, 'invalid', 'invalid after rejected prepare');
      assert.ok(failed.errors['shipping.taxCode'], 'tax error keyed by full path');
      assert.ok(retry.fields.taxCode.$('[data-error]').text().indexOf('late tax failure') !== -1, 'tax error shown');
      assert.ok(isVisible(retry.fields.taxCode), 'error field visible');
      assert.ok(!retry.model.hasChanged(), 'model untouched');
      retry.form.remove();
    }
  }
];

//Give helpers access to the realm's Backbone instance used by each case.
for (var caseIndex = 0; caseIndex < cases.length; caseIndex++) {
  (function(entry) {
    var originalRun = entry.run;
    entry.run = function(context) {
      _Backbone = context.Backbone;
      return originalRun(context);
    };
  })(cases[caseIndex]);
}

export default cases;
