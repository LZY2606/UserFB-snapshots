import vendor from './core/vendor';
import Geometry from './Geometry';
import BoundingBox from './math/BoundingBox';

/**
 * A single glTF morph target. Every delta array is stored relative to the
 * base shape (morph target deltas in glTF). An attribute missing in the
 * target is represented by a null array and is treated as zero.
 *
 * The stored arrays are shared read-only data, they must never be mutated.
 *
 * @constructor clay.MorphTarget
 * @param {Object} [opts]
 * @param {string} [opts.name]
 * @param {Float32Array} [opts.position] POSITION deltas, vec3 per vertex
 * @param {Float32Array} [opts.normal] NORMAL deltas, vec3 per vertex
 * @param {Float32Array} [opts.tangent] TANGENT xyz deltas, vec3 per vertex
 */
var MorphTarget = function (opts) {
    opts = opts || {};
    this.name = opts.name || '';
    this.position = opts.position || null;
    this.normal = opts.normal || null;
    this.tangent = opts.tangent || null;
};

function copyArray(arr) {
    if (!arr) {
        return null;
    }
    var Ctor = arr.constructor || vendor.Float32Array;
    var ret = new Ctor(arr.length);
    ret.set(arr);
    return ret;
}

/**
 * Build the mutable geometry holding the morphed draw attributes for a
 * primitive template. Base attributes and morph target deltas are kept apart
 * so the shared source data stays untouched while the work arrays can be
 * rewritten every frame.
 *
 * @param {clay.Geometry} geometry Parsed template geometry
 * @param {MorphTarget[]} targets
 * @return {clay.Geometry} A dynamic geometry carrying a `morph` descriptor
 */
function createMorphGeometry(geometry, targets) {
    var morphGeo = new Geometry({
        dynamic: true,
        name: geometry.name,
        boundingBox: new BoundingBox()
    });

    var sourceAttributes = geometry.attributes;
    for (var name in sourceAttributes) {
        if (!sourceAttributes.hasOwnProperty(name)) {
            continue;
        }
        var sourceAttr = sourceAttributes[name];
        if (!sourceAttr.value) {
            continue;
        }
        var attr = morphGeo.attributes[name];
        attr.type = sourceAttr.type;
        // Work arrays are private copies of every enabled attribute.
        attr.value = copyArray(sourceAttr.value);
    }
    if (geometry.indices) {
        // Indices are read-only and can be shared by every instance.
        morphGeo.indices = geometry.indices;
    }

    morphGeo.boundingBox.copy(geometry.boundingBox);

    morphGeo.morph = {
        targets: targets,
        weightCount: targets.length,
        basePosition: copyArray(geometry.attributes.position.value),
        baseNormal: copyArray(geometry.attributes.normal.value),
        // Tangent is vec4, only the xyz parts are morphed.
        baseTangent: copyArray(geometry.attributes.tangent.value)
    };

    return morphGeo;
}

/**
 * Create a per-node work geometry for a primitive whose template already
 * carries morph data. Targets, base arrays and indices are shared, while the
 * draw attributes and bounding box are owned by the new instance.
 *
 * @param {clay.Geometry} geometry Template geometry with a `morph` descriptor
 * @return {clay.Geometry}
 */
function createInstanceMorphGeometry(geometry) {
    var instance = new Geometry({
        dynamic: true,
        name: geometry.name,
        boundingBox: new BoundingBox()
    });

    var sourceAttributes = geometry.attributes;
    for (var name in sourceAttributes) {
        if (!sourceAttributes.hasOwnProperty(name)) {
            continue;
        }
        var sourceAttr = sourceAttributes[name];
        if (!sourceAttr.value) {
            continue;
        }
        var attr = instance.attributes[name];
        attr.type = sourceAttr.type;
        attr.value = copyArray(sourceAttr.value);
    }
    instance.indices = geometry.indices;
    // Same immutable morph descriptor (base shapes + deltas).
    instance.morph = geometry.morph;

    // Every instance starts at the zero-weight pose, i.e. the base shape.
    resetMorphGeometry(instance);
    return instance;
}

function resetMorphGeometry(geometry) {
    var morph = geometry.morph;
    var attributes = geometry.attributes;
    if (morph.basePosition) {
        attributes.position.value.set(morph.basePosition);
    }
    if (morph.baseNormal && attributes.normal.value) {
        attributes.normal.value.set(morph.baseNormal);
    }
    if (morph.baseTangent && attributes.tangent.value) {
        attributes.tangent.value.set(morph.baseTangent);
    }
    geometry.updateBoundingBox();
}

function isZeroLength(x, y, z) {
    return !(isFinite(x) && isFinite(y) && isFinite(z))
        || (x === 0 && y === 0 && z === 0);
}

/**
 * Apply node morph weights to the mutable draw attributes of one geometry.
 *
 * Position is base + sum(weight * delta). Normals get the same incremental
 * treatment and are then normalized. Tangents only morph their xyz parts, are
 * re-orthogonalized against the morphed normal (Gram-Schmidt) and keep the
 * base tangent w handedness. Degenerate directions fall back to the base
 * direction instead of producing NaNs.
 *
 * Everything is evaluated in mesh bind space. The resulting positions then
 * go through the existing skinning / offsetMatrix path untouched.
 *
 * @param {clay.Geometry} geometry Geometry carrying a `morph` descriptor
 * @param {Float32Array|number[]} weights One weight per morph target
 */
function applyMorphWeights(geometry, weights) {
    var morph = geometry.morph;
    if (!morph) {
        return;
    }

    var targets = morph.targets;
    var targetCount = morph.weightCount;
    var attributes = geometry.attributes;

    var position = attributes.position.value;
    var basePosition = morph.basePosition;
    var vertexCount = position.length / 3;

    // Positions: base + sum(weight * delta)
    for (var i = 0; i < position.length; i++) {
        var value = basePosition[i];
        for (var t = 0; t < targetCount; t++) {
            var delta = targets[t].position;
            if (delta) {
                value += weights[t] * delta[i];
            }
        }
        position[i] = value;
    }

    // Normals: add deltas first, then unitize. Zero length keeps the base.
    var normal = attributes.normal.value;
    var baseNormal = morph.baseNormal;
    if (normal && baseNormal) {
        for (var v = 0; v < vertexCount; v++) {
            var i3 = v * 3;
            var nx = baseNormal[i3];
            var ny = baseNormal[i3 + 1];
            var nz = baseNormal[i3 + 2];
            for (var k = 0; k < targetCount; k++) {
                var normalDelta = targets[k].normal;
                if (normalDelta) {
                    var w = weights[k];
                    nx += w * normalDelta[i3];
                    ny += w * normalDelta[i3 + 1];
                    nz += w * normalDelta[i3 + 2];
                }
            }
            if (isZeroLength(nx, ny, nz)) {
                normal[i3] = baseNormal[i3];
                normal[i3 + 1] = baseNormal[i3 + 1];
                normal[i3 + 2] = baseNormal[i3 + 2];
            }
            else {
                var invLen = 1 / Math.sqrt(nx * nx + ny * ny + nz * nz);
                normal[i3] = nx * invLen;
                normal[i3 + 1] = ny * invLen;
                normal[i3 + 2] = nz * invLen;
            }
        }
    }

    // Tangents: morph xyz only, orthogonalize against the morphed normal,
    // unitize and preserve the base tangent w (handedness).
    var tangent = attributes.tangent.value;
    var baseTangent = morph.baseTangent;
    if (tangent && baseTangent) {
        for (var j = 0; j < vertexCount; j++) {
            var j3 = j * 3;
            var j4 = j * 4;
            var tx = baseTangent[j4];
            var ty = baseTangent[j4 + 1];
            var tz = baseTangent[j4 + 2];
            for (var m = 0; m < targetCount; m++) {
                var tangentDelta = targets[m].tangent;
                if (tangentDelta) {
                    var tw = weights[m];
                    tx += tw * tangentDelta[j3];
                    ty += tw * tangentDelta[j3 + 1];
                    tz += tw * tangentDelta[j3 + 2];
                }
            }
            // Gram-Schmidt against the already morphed normal.
            var morphedNormal = normal || baseNormal;
            var mnx = morphedNormal ? morphedNormal[j3] : 0;
            var mny = morphedNormal ? morphedNormal[j3 + 1] : 0;
            var mnz = morphedNormal ? morphedNormal[j3 + 2] : 0;
            var dot = tx * mnx + ty * mny + tz * mnz;
            tx -= dot * mnx;
            ty -= dot * mny;
            tz -= dot * mnz;

            if (isZeroLength(tx, ty, tz)) {
                tangent[j4] = baseTangent[j4];
                tangent[j4 + 1] = baseTangent[j4 + 1];
                tangent[j4 + 2] = baseTangent[j4 + 2];
            }
            else {
                var tInvLen = 1 / Math.sqrt(tx * tx + ty * ty + tz * tz);
                tangent[j4] = tx * tInvLen;
                tangent[j4 + 1] = ty * tInvLen;
                tangent[j4 + 2] = tz * tInvLen;
            }
            // The w component keeps the base handedness.
            tangent[j4 + 3] = baseTangent[j4 + 3];
        }
    }

    // Bounding box belongs to this instance and follows the morphed points.
    geometry.updateBoundingBox();

    // Notify the existing buffer upload mechanism without replacing the
    // geometry object or touching unrelated attributes / indices.
    geometry.dirtyAttribute('position');
    if (normal) {
        geometry.dirtyAttribute('normal');
    }
    if (tangent) {
        geometry.dirtyAttribute('tangent');
    }
}

export {
    MorphTarget,
    createMorphGeometry,
    createInstanceMorphGeometry,
    applyMorphWeights
};
