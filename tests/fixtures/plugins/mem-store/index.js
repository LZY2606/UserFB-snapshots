'use strict';

// A fresh in-memory key/value store per setup() call. Two groups may reuse
// this exact package module and the local service name "store"; each group
// gets its own setup invocation and therefore its own data table.

var instances = [];
var destroyed = [];

function setup(options, imports, register) {
    options = options || {};
    var id = options.id || 'store-' + instances.length;
    var data = {};
    Object.keys(options.initial || {}).forEach(function (key) {
        data[key] = options.initial[key];
    });

    instances.push(id);

    var store = {
        id: id,
        get: function (key, callback) {
            var value = data[key];
            if (typeof callback === 'function') return callback(value);
            return value;
        },
        put: function (key, value, callback) {
            data[key] = value;
            if (typeof callback === 'function') return callback();
        },
        del: function (key, callback) {
            delete data[key];
            if (typeof callback === 'function') return callback();
        },
        keys: function (callback) {
            var keys = Object.keys(data);
            if (typeof callback === 'function') return callback(keys);
            return keys;
        },
        all: function () {
            return data;
        }
    };

    register(null, {
        store: {
            get: store.get,
            put: store.put,
            del: store.del,
            keys: store.keys,
            all: store.all
        },
        onDestroy: function () {
            destroyed.push(id);
            data = {};
        }
    });
}

setup.instances = instances;
setup.destroyed = destroyed;

module.exports = setup;
