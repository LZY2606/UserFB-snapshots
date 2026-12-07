'use strict';

// Consumes the local "store" service of its own group and provides a "reader"
// service that snapshots every record in that group's private store.

module.exports = function setup(options, imports, register) {
    var store = imports.store;

    var reader = {
        snapshot: function (callback) {
            store.keys(function (keys) {
                var out = {};
                if (!keys.length) return callback(null, out);
                var pending = keys.length;
                keys.forEach(function (key) {
                    store.get(key, function (value) {
                        out[key] = value;
                        pending -= 1;
                        if (pending === 0) callback(null, out);
                    });
                });
            });
        },
        read: function (key, callback) {
            store.get(key, callback);
        }
    };

    register(null, { reader: reader });
};
