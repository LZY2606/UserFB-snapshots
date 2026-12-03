/**
 * Subflow versioning for the editor model.
 *
 * Published versions are *ordinary* `type: "subflow"` definitions that live in
 * the same `RED.nodes` subflows map as editable templates and carry
 * `revision: { family, version }`. Instance nodes keep using the existing
 * `type: "subflow:<subflowId>"` binding, so exported files remain usable by
 * the existing runtime/import path.
 *
 * This module deliberately does not maintain a separate version table:
 *  - publishSubflowVersion snapshots the source template, its internal nodes
 *    and its subflow closure through the existing serialization + import
 *    copy mechanism;
 *  - createCompleteNodeSet / createExportableNodeSet already serialize every
 *    subflow (revision included, see convertSubflow) and their closures;
 *  - planSubflowUpgrade / applySubflowUpgrade only mutate the original
 *    instance objects and record one batched RED.history operation whose
 *    undo/redo branch lives in editor/history.js.
 */
(function () {
    "use strict";

    var planRecords = new WeakMap(); // plan object -> internal verification record

    // -----------------------------------------------------------------------
    // Small helpers
    // -----------------------------------------------------------------------

    function deepClone(value) {
        if (value === null || typeof value !== "object") {
            return value;
        }
        if (Array.isArray(value)) {
            return value.map(deepClone);
        }
        var out = {};
        Object.keys(value).forEach(function (key) {
            out[key] = deepClone(value[key]);
        });
        return out;
    }

    function stableStringify(value) {
        return JSON.stringify(sortKeys(value));
        function sortKeys(v) {
            if (Array.isArray(v)) {
                return v.map(sortKeys);
            }
            if (v !== null && typeof v === "object") {
                var out = {};
                Object.keys(v).sort().forEach(function (key) {
                    out[key] = sortKeys(v[key]);
                });
                return out;
            }
            return v;
        }
    }

    function error(message) {
        var e = new Error(message);
        e.code = "SUBFLOW_VERSION";
        return e;
    }

    /** The family id of a subflow definition: its revision.family for a
     *  published snapshot, or its own id for an editable source template. */
    function familyOf(sf) {
        if (!sf) {
            return null;
        }
        return sf.revision ? sf.revision.family : sf.id;
    }

    /** Next version number for a family, scanning the real model so that
     *  versions imported from a saved file continue the sequence. */
    function nextVersion(familyId) {
        var max = 0;
        RED.nodes.eachSubflow(function (sf) {
            if (sf.revision && sf.revision.family === familyId) {
                var v = parseInt(sf.revision.version, 10);
                if (Number.isInteger(v) && v > max) {
                    max = v;
                }
            }
        });
        return max + 1;
    }

    function asId(ref) {
        if (ref == null) {
            return null;
        }
        if (typeof ref === "string") {
            return ref;
        }
        return ref.id;
    }

    // -----------------------------------------------------------------------
    // Publishing
    // -----------------------------------------------------------------------

    /**
     * Walk the template closure before any mutation.
     *
     * Returns { copies: Map<sourceId, plan>, external: Set<publishedId> }.
     *  - Editable source templates (no revision) reached through `subflow:`
     *    references are scheduled for an independent snapshot; the same
     *    source is copied at most once per operation.
     *  - References that already point at a published version are treated as
     *    exact external bindings and are left untouched.
     *  - Missing dependencies and recursive *template* references throw.
     *    Ordinary wiring cycles between plain nodes are never inspected.
     */
    function planPublishClosure(templateId) {
        var root = RED.nodes.subflow(templateId);
        if (!root) {
            throw error('publishSubflowVersion: unknown subflow template "' + templateId + '"');
        }
        if (root.revision) {
            throw error('publishSubflowVersion: "' + templateId +
                '" is a published version and cannot be published as an editable source');
        }

        var copies = new Map();
        var external = new Set();
        var active = new Set();

        function visit(refId, referencedBy) {
            var sf = RED.nodes.subflow(refId);
            if (!sf) {
                throw error('publishSubflowVersion: missing subflow dependency "' + refId + '"' +
                    (referencedBy ? ' (referenced by node in "' + referencedBy + '")' : ''));
            }
            if (sf.revision) {
                // Already a published snapshot: preserve the exact binding and
                // do not copy its definition into this operation.
                external.add(refId);
                return null;
            }
            if (active.has(refId)) {
                throw error('publishSubflowVersion: recursive subflow template reference: ' +
                    Array.prototype.slice.call(active, refId).join(' -> '));
            }
            if (copies.has(refId)) {
                return copies.get(refId);
            }

            var plan = { sourceId: refId, family: refId, version: nextVersion(refId), name: sf.name };
            copies.set(refId, plan);
            active.add(refId);

            var ownNodes = RED.nodes.filterNodes({ z: refId });
            for (var i = 0; i < ownNodes.length; i++) {
                var node = ownNodes[i];
                if (typeof node.type === "string" && node.type.indexOf("subflow:") === 0) {
                    visit(node.type.substring(8), node.id);
                }
            }

            active.delete(refId);
            return plan;
        }

        visit(templateId);
        return { root: root, copies: copies, external: external };
    }

    /**
     * Serialize a subflow *definition* root in the same shape as the internal
     * convertSubflow, including port wiring. convertSubflow is private to
     * nodes.js; this only produces the plain JSON the existing importer
     * understands - the live model remains the single source of truth.
     */
    function serializeSubflowRoot(n) {
        var node = {
            id: n.id,
            type: "subflow",
            name: n.name,
            info: n.info,
            category: n.category,
            in: [],
            out: [],
            env: deepClone(n.env || []),
            meta: n.meta ? deepClone(n.meta) : n.meta
        };
        if (n.color) {
            node.color = n.color;
        }

        (n.in || []).forEach(function (p) {
            var nIn = { x: p.x, y: p.y, wires: [] };
            if (p.id != null) {
                // Links leaving an input port live in the port node's out list.
                var outLinks = RED.nodes.getNodeLinks(p.id, 0);
                outLinks.forEach(function (l) {
                    if (l.target && l.target.type !== "subflow") {
                        nIn.wires.push({ id: l.target.id });
                    }
                });
            }
            node.in.push(nIn);
        });

        (n.out || []).forEach(function (p) {
            var nOut = { x: p.x, y: p.y, wires: [] };
            if (p.id != null) {
                // Links arriving at an output port live in the port node's in list.
                var inLinks = RED.nodes.getNodeLinks(p.id, 1);
                inLinks.forEach(function (l) {
                    if (l.source && l.source.type !== "subflow") {
                        nOut.wires.push({ id: l.source.id, port: l.sourcePort });
                    } else {
                        nOut.wires.push({ id: n.id, port: 0 });
                    }
                });
            }
            node.out.push(nOut);
        });

        if ((n.in || []).length > 0 && n.inputLabels && !/^\s*$/.test(n.inputLabels.join(""))) {
            node.inputLabels = n.inputLabels.slice();
        }
        if ((n.out || []).length > 0 && n.outputLabels && !/^\s*$/.test(n.outputLabels.join(""))) {
            node.outputLabels = n.outputLabels.slice();
        }
        if (n.icon && n.icon !== "node-red/subflow.svg") {
            node.icon = n.icon;
        }
        if (n.status && n.status.id != null) {
            var status = { x: n.status.x, y: n.status.y, wires: [] };
            RED.nodes.getNodeLinks(n.status.id, 1).forEach(function (l) {
                if (l.source && l.source.type !== "subflow") {
                    status.wires.push({ id: l.source.id, port: l.sourcePort });
                } else {
                    status.wires.push({ id: n.id, port: 0 });
                }
            });
            node.status = status;
        }
        return node;
    }

    /** Collect config nodes referenced by the given nodes (defaults with a
     *  node type, plus conf-type env entries), transitively. */
    function collectConfigNodes(seedNodes) {
        var ids = new Set();
        var queue = [];
        function consider(ref) {
            if (ref == null) {
                return;
            }
            var list = Array.isArray(ref) ? ref : [ref];
            list.forEach(function (id) {
                if (typeof id !== "string" || ids.has(id)) {
                    return;
                }
                var c = RED.nodes.node(id);
                if (c && c._def && c._def.category === "config") {
                    ids.add(id);
                    queue.push(c);
                }
            });
        }
        function scanNode(n) {
            if (!n || !n._def || !n._def.defaults) {
                return;
            }
            Object.keys(n._def.defaults).forEach(function (d) {
                if (n._def.defaults[d] && n._def.defaults[d].type) {
                    consider(n[d]);
                }
            });
            if (Array.isArray(n.env)) {
                n.env.forEach(function (prop) {
                    if (prop && prop.type === "conf-type" && prop.value) {
                        consider(prop.value);
                    }
                });
            }
        }
        seedNodes.forEach(scanNode);
        while (queue.length) {
            scanNode(queue.shift());
        }
        return ids;
    }

    function buildPublishPayload(closure) {
        var payload = [];
        var importMap = {};
        var configSeeds = [];
        var includedConfig = new Set();

        closure.copies.forEach(function (plan) {
            var sf = RED.nodes.subflow(plan.sourceId);

            var rootJson = serializeSubflowRoot(sf);
            // Keep the original id in the payload; import with generateIds
            // remaps every id and every reference through its node_map. The
            // revision marker travels with the definition.
            rootJson.revision = { family: plan.family, version: plan.version };
            payload.push(rootJson);
            importMap[rootJson.id] = "copy";

            var ownNodes = RED.nodes.filterNodes({ z: plan.sourceId });
            ownNodes.forEach(function (node) {
                payload.push(deepClone(RED.nodes.convertNode(node, { credentials: false })));
                importMap[node.id] = "copy";
                configSeeds.push(node);
            });

            // Config nodes owned by this subflow tab.
            RED.nodes.eachConfig(function (c) {
                if (c.z === plan.sourceId) {
                    configSeeds.push(c);
                }
            });
        });

        // Config nodes explicitly referenced by copied nodes.
        var referencedConfigIds = collectConfigNodes(configSeeds);
        configSeeds.forEach(function (c) {
            if (c && c._def && c._def.category === "config" && !includedConfig.has(c.id)) {
                includedConfig.add(c.id);
                payload.push(deepClone(RED.nodes.convertNode(c, { credentials: false })));
                importMap[c.id] = "copy";
            }
        });
        referencedConfigIds.forEach(function (id) {
            if (!includedConfig.has(id)) {
                var c = RED.nodes.node(id);
                if (c) {
                    includedConfig.add(id);
                    payload.push(deepClone(RED.nodes.convertNode(c, { credentials: false })));
                    importMap[id] = "copy";
                }
            }
        });

        return { payload: payload, importMap: importMap };
    }

    function publishSubflowVersion(templateId) {
        templateId = asId(templateId);
        // Full read-only validation first: a missing dependency or a template
        // cycle throws before anything is copied, so no half version exists.
        var closure = planPublishClosure(templateId);
        var rootPlan = closure.copies.get(templateId);
        var built = buildPublishPayload(closure);

        // Reuse the existing import copy mechanism: generateIds allocates new
        // ids for every definition/node/config and remaps wires, z and
        // subflow: references via its node_map. importMap "copy" also skips
        // checkForMatchingSubflow against the live source templates.
        var result = RED.nodes.import(built.payload, {
            generateIds: true,
            importMap: built.importMap
        });

        // addSubflow's copy path deduplicates display names ("X (1)"); a
        // version snapshot must capture the source name as it was at publish.
        (result.subflows || []).forEach(function (sfNew) {
            if (sfNew.revision) {
                var plan = closure.copies.get(sfNew.revision.family);
                if (plan && plan.name !== undefined && plan.name !== null) {
                    sfNew.name = plan.name;
                }
            }
        });

        var rootSnapshot = (result.subflows || []).find(function (sfNew) {
            return sfNew.revision &&
                sfNew.revision.family === templateId &&
                sfNew.revision.version === rootPlan.version;
        });
        if (!rootSnapshot) {
            throw error('publishSubflowVersion: failed to materialize snapshot for "' + templateId + '"');
        }

        RED.events.emit("subflow:published", {
            family: templateId,
            version: rootPlan.version,
            subflowId: rootSnapshot.id,
            copies: Array.from(closure.copies.values()).map(function (p) {
                return { family: p.family, version: p.version };
            })
        });

        return { family: templateId, version: rootPlan.version, subflowId: rootSnapshot.id };
    }

    // -----------------------------------------------------------------------
    // Upgrade planning
    // -----------------------------------------------------------------------

    function normalizeRenames(renames) {
        var map = new Map();
        if (renames == null) {
            return { map: map, invalid: null };
        }
        if (typeof renames !== "object" || Array.isArray(renames)) {
            return { map: map, invalid: "renames must be an object mapping old parameter names to new names" };
        }
        var seenTargets = new Set();
        Object.keys(renames).forEach(function (from) {
            var to = renames[from];
            if (typeof to !== "string" || to === "") {
                map.set(from, null); // mark invalid below
                return;
            }
            if (seenTargets.has(to)) {
                map.set(from, null);
                return;
            }
            seenTargets.add(to);
            map.set(from, to);
        });
        var invalid = null;
        Object.keys(renames).forEach(function (from) {
            if (map.get(from) === null) {
                invalid = 'renames must be a one-to-one map; invalid target for "' + from + '"';
            }
        });
        return { map: map, invalid: invalid };
    }

    /**
     * Compute the env array to write for one instance.
     *
     * An env entry present on the instance is an explicit override (or an
     * instance-owned variable); absence means inheritance and must stay absent.
     * Explicit overrides keep every field and an independent value copy; only
     * a renamed parameter's `name` changes. Type compatibility is enforced
     * against the target declaration - no string/number coercion.
     */
    function planInstanceEnv(node, bound, target, renameMap) {
        var oldDeclNames = new Set((bound.env || []).map(function (e) { return e && e.name; }));
        var targetDecls = new Map((target.env || []).map(function (e) { return [e.name, e]; }));
        var sourceEnv = Array.isArray(node.env) ? node.env : [];
        var out = [];
        var outNames = new Set();

        for (var i = 0; i < sourceEnv.length; i++) {
            var item = sourceEnv[i];
            if (!item || typeof item.name !== "string") {
                return { conflict: "env entry is missing a parameter name" };
            }
            var declaredOld = oldDeclNames.has(item.name);
            var outName = (declaredOld && renameMap.get(item.name)) || item.name;
            var itemType = item.type || "str";

            if (declaredOld) {
                var targetDecl = targetDecls.get(outName);
                if (!targetDecl) {
                    return {
                        conflict: 'explicit override of parameter "' + item.name +
                            '" cannot be carried to target parameter "' + outName +
                            '": the parameter is not declared in the target version'
                    };
                }
                var targetType = targetDecl.type || "str";
                if (itemType !== targetType) {
                    return {
                        conflict: 'parameter "' + item.name + '" has type "' + itemType +
                            '" but target parameter "' + outName + '" has type "' + targetType +
                            '"; explicit overrides cannot be converted automatically'
                    };
                }
            } else {
                // Instance-owned variable not declared by the bound definition.
                var ownTargetDecl = targetDecls.get(outName);
                if (ownTargetDecl) {
                    var ownTargetType = ownTargetDecl.type || "str";
                    if (itemType !== ownTargetType) {
                        return {
                            conflict: 'instance variable "' + outName + '" has type "' + itemType +
                                '" but the target declares "' + outName + '" as type "' + ownTargetType + '"'
                        };
                    }
                }
            }

            if (outNames.has(outName)) {
                return { conflict: 'duplicate env parameter name "' + outName + '" after rename/migration' };
            }
            outNames.add(outName);

            var cloned = deepClone(item);
            cloned.name = outName; // only the name changes for renamed entries
            out.push(cloned);
        }
        return { env: out };
    }

    function fingerprintInstance(node) {
        return stableStringify({ type: node.type, env: node.env });
    }

    function fingerprintTargetClosure(targetId) {
        var sf = RED.nodes.subflow(targetId);
        if (!sf) {
            return null;
        }
        var set = [sf].concat(RED.nodes.filterNodes({ z: targetId }));
        RED.nodes.eachConfig(function (c) {
            if (c.z === targetId) {
                set.push(c);
            }
        });
        return stableStringify(RED.nodes.createExportableNodeSet(set));
    }

    function planSubflowUpgrade(instanceIds, targetSubflowId, renames) {
        var ids = (Array.isArray(instanceIds) ? instanceIds
            : (instanceIds == null ? [] : [instanceIds])).map(asId);
        var renameInfo = normalizeRenames(renames);
        var target = RED.nodes.subflow(targetSubflowId);

        function conflictForAll(reason) {
            return {
                ok: false,
                conflicts: ids.map(function (id) { return { id: id, reason: reason }; }),
                changes: []
            };
        }

        if (!target || !target.revision) {
            var plan0 = conflictForAll('target "' + targetSubflowId +
                '" is not a published subflow version (publish it first)');
            recordPlan(plan0, {
                ids: ids, targetId: targetSubflowId, renames: renames || {},
                renameInfo: renameInfo, targetFp: null, instanceFp: {}, preview: null, consumed: false
            });
            return plan0;
        }
        if (renameInfo.invalid) {
            var planR = conflictForAll(renameInfo.invalid);
            recordPlan(planR, {
                ids: ids, targetId: target.id, renames: renames || {},
                renameInfo: renameInfo, targetFp: fingerprintTargetClosure(target.id),
                instanceFp: {}, preview: null, consumed: false
            });
            return planR;
        }

        var targetFamily = target.revision.family;
        var conflicts = [];
        var changes = [];
        var instanceFp = {};

        ids.forEach(function (id) {
            var node = RED.nodes.node(id);
            if (!node) {
                conflicts.push({ id: id, reason: "instance node does not exist" });
                return;
            }
            instanceFp[id] = fingerprintInstance(node);

            if (typeof node.type !== "string" || node.type.indexOf("subflow:") !== 0) {
                conflicts.push({ id: id, reason: 'node "' + id + '" is not a subflow instance (' + node.type + ")" });
                return;
            }
            var boundId = node.type.substring(8);
            var bound = RED.nodes.subflow(boundId);
            if (!bound) {
                conflicts.push({ id: id, reason: 'bound subflow "' + boundId + '" is missing' });
                return;
            }
            if (familyOf(bound) !== targetFamily) {
                conflicts.push({
                    id: id,
                    reason: 'instance family "' + familyOf(bound) +
                        '" does not match target family "' + targetFamily + '"'
                });
                return;
            }
            if ((bound.in || []).length !== (target.in || []).length ||
                (bound.out || []).length !== (target.out || []).length) {
                conflicts.push({
                    id: id,
                    reason: "input/output port count differs from target version (" +
                        (bound.in || []).length + "/" + (bound.out || []).length +
                        " vs " + (target.in || []).length + "/" + (target.out || []).length + "); wiring is not migrated"
                });
                return;
            }

            var planned = planInstanceEnv(node, bound, target, renameInfo.map);
            if (planned.conflict) {
                conflicts.push({ id: id, reason: planned.conflict });
                return;
            }
            changes.push({
                id: id,
                oldType: node.type,
                newType: "subflow:" + target.id,
                env: planned.env
            });
        });

        var plan = { ok: conflicts.length === 0, conflicts: conflicts, changes: changes };
        recordPlan(plan, {
            ids: ids,
            targetId: target.id,
            renames: renames || {},
            renameMap: renameInfo.map,
            targetFp: fingerprintTargetClosure(target.id),
            instanceFp: instanceFp,
            preview: {
                ok: plan.ok,
                conflicts: deepClone(conflicts),
                changes: deepClone(changes)
            },
            consumed: false
        });
        return plan;
    }

    function recordPlan(plan, record) {
        planRecords.set(plan, record);
    }

    function changesEqual(a, b) {
        return stableStringify(a) === stableStringify(b);
    }

    // -----------------------------------------------------------------------
    // Applying a plan (atomic batch + one history operation)
    // -----------------------------------------------------------------------

    function moveInstanceIndex(node, fromId, toId) {
        var from = RED.nodes.subflow(fromId);
        if (from && Array.isArray(from.instances)) {
            var idx = from.instances.indexOf(node);
            if (idx !== -1) {
                from.instances.splice(idx, 1);
            }
        }
        var to = RED.nodes.subflow(toId);
        if (to && Array.isArray(to.instances) && to.instances.indexOf(node) === -1) {
            to.instances.push(node);
        }
    }

    function applySubflowUpgrade(plan) {
        var record = planRecords.get(plan);
        if (!record) {
            return { ok: false, conflicts: [{ id: "*", reason: "unknown upgrade plan object" }] };
        }
        if (record.consumed) {
            return {
                ok: false,
                conflicts: record.ids.map(function (id) {
                    return { id: id, reason: "this upgrade plan has already been applied" };
                })
            };
        }

        // Re-verify the whole batch against the live model before touching
        // anything: existence, current type/env of every instance, and the
        // target definition together with its published dependencies.
        var conflicts = [];
        record.ids.forEach(function (id) {
            var node = RED.nodes.node(id);
            if (!node) {
                conflicts.push({ id: id, reason: "instance no longer exists" });
                return;
            }
            if (record.instanceFp[id] !== fingerprintInstance(node)) {
                conflicts.push({ id: id, reason: "instance configuration changed after the preview" });
            }
        });

        var targetFpNow = fingerprintTargetClosure(record.targetId);
        if (record.targetFp !== null && targetFpNow !== record.targetFp) {
            record.ids.forEach(function (id) {
                conflicts.push({ id: id, reason: "target published definition or its dependencies changed after the preview" });
            });
        }

        var fresh = planSubflowUpgrade(record.ids, record.targetId, record.renames);
        fresh.conflicts.forEach(function (c) { conflicts.push(c); });

        if (record.preview && record.preview.changes) {
            if (!changesEqual(fresh.changes, record.preview.changes)) {
                record.ids.forEach(function (id) {
                    if (!conflicts.some(function (c) { return c.id === id; })) {
                        conflicts.push({ id: id, reason: "planned values no longer match the current model" });
                    }
                });
            }
        }

        // Deduplicate identical conflict entries while preserving order.
        var seenConflict = new Set();
        conflicts = conflicts.filter(function (c) {
            var key = c.id + "|" + c.reason;
            if (seenConflict.has(key)) {
                return false;
            }
            seenConflict.add(key);
            return true;
        });

        if (conflicts.length > 0 || !fresh.ok) {
            // Whole batch rejected: no node, dirty flag, index or history change.
            return { ok: false, conflicts: conflicts };
        }

        if (record.ids.length === 0) {
            // Nothing selected: a successful no-op commit creates no history.
            record.consumed = true;
            return { ok: true };
        }

        var target = RED.nodes.subflow(record.targetId);
        var dirtyBefore = RED.nodes.dirty();
        var historyEvent = { t: "subflowUpgrade", dirty: dirtyBefore, items: [] };
        var committedNodes = [];

        // Commit every instance on its ORIGINAL object. All mutations happen
        // before any event is emitted so listeners observe one consistent
        // batch.
        fresh.changes.forEach(function (change) {
            var node = RED.nodes.node(change.id);
            var oldSfId = change.oldType.substring(8);
            var beforeState = {
                type: node.type,
                def: node._def,
                env: deepClone(Array.isArray(node.env) ? node.env : []),
                inputs: node.inputs,
                outputs: node.outputs,
                changed: !!node.changed
            };

            node.type = change.newType;
            node._def = RED.nodes.getType(change.newType);
            node.env = deepClone(change.env);
            node.inputs = (target.in || []).length;
            node.outputs = (target.out || []).length;
            node.changed = true;
            node.dirty = true;

            moveInstanceIndex(node, oldSfId, record.targetId);

            historyEvent.items.push({ id: change.id, node: node, state: beforeState });
            committedNodes.push(node);
        });

        RED.nodes.dirty(true);
        RED.history.push(historyEvent);
        record.consumed = true;

        // Single batch-consistent notification pass.
        committedNodes.forEach(function (node) {
            RED.events.emit("nodes:change", node);
        });

        RED.events.emit("subflow:upgrade", { target: record.targetId, count: committedNodes.length });
        return { ok: true };
    }

    // -----------------------------------------------------------------------
    // Install on the existing RED.nodes API (no parallel model).
    // -----------------------------------------------------------------------
    RED.nodes.publishSubflowVersion = publishSubflowVersion;
    RED.nodes.planSubflowUpgrade = planSubflowUpgrade;
    RED.nodes.applySubflowUpgrade = applySubflowUpgrade;
})();
