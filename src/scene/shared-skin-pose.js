import { Debug } from '../core/debug.js';
import { math } from '../core/math/math.js';
import { Mat4 } from '../core/math/mat4.js';
import { FILTER_NEAREST, PIXELFORMAT_RGBA32F, TEXTURELOCK_READ } from '../platform/graphics/constants.js';
import { Texture } from '../platform/graphics/texture.js';

/**
 * @import { SkinInstance } from './skin-instance.js'
 * @import { MeshInstance } from './mesh-instance.js'
 * @import { GraphNode } from './graph-node.js'
 */

let sharedSkinPoseId = 0;

/**
 * A shared skin pose publishes a single world-space bone palette for one borrowed
 * {@link SkinInstance} and lets any number of {@link MeshInstance} consumers draw with it.
 *
 * The pose borrows the source's `skin`, resolved `bones` and `inverseBindPose` arrays - it never
 * mutates them and never destroys them. The matrix array, the 12-float-per-bone palette snapshot
 * and the palette texture are owned by the pose.
 *
 * The published palette matrices are `bone.getWorldTransform() * skin.inverseBindPose[i]`, i.e.
 * they already transform bind-local vertices into world space. A shader variant compiled with the
 * shared skin define uses the weighted palette matrix directly as its model matrix, so the draw
 * node's transform is not applied a second time.
 *
 * Publishing is split in two stages:
 *
 * 1. CPU round (`prepareCpu`, driven by {@link Renderer#updateCpuSkinMatrices} /
 *    {@link Renderer#beginFrame}): every bone is evaluated exactly once per round and the owned
 *    palette snapshot is refreshed.
 * 2. GPU upload (`ensureGpuUploaded`, driven by {@link Renderer#updateGpuSkinMatrices} or
 *    {@link Renderer#setSkinning}): the snapshot is uploaded to the owned texture at most once per
 *    CPU round. Repeated passes, reordered draws or bone edits between passes never re-sample the
 *    bones or re-upload until the next CPU round.
 *
 * @category Graphics
 */
class SharedSkinPose {
    /**
     * @param {SkinInstance} sourceSkinInstance - The source skin instance whose skin, bones and
     * inverse bind matrices are borrowed.
     */
    constructor(sourceSkinInstance) {

        if (!sourceSkinInstance || typeof sourceSkinInstance !== 'object' || !sourceSkinInstance.skin) {
            throw new RangeError('SharedSkinPose requires a resolved SkinInstance source.');
        }

        const skin = sourceSkinInstance.skin;
        const inverseBindPose = skin.inverseBindPose;
        const bones = sourceSkinInstance.bones;

        if (!Array.isArray(inverseBindPose) || inverseBindPose.length === 0) {
            throw new RangeError('SharedSkinPose source skin has no non-empty inverse bind pose list.');
        }
        if (!Array.isArray(bones) || bones.length !== inverseBindPose.length) {
            throw new RangeError('SharedSkinPose source must expose a complete bone list matching the inverse bind pose count.');
        }
        for (let i = 0; i < bones.length; i++) {
            if (!bones[i] || typeof bones[i].getWorldTransform !== 'function') {
                throw new RangeError(`SharedSkinPose source bone ${i} is not a resolved GraphNode.`);
            }
        }
        if (!skin.device) {
            throw new RangeError('SharedSkinPose source skin has no graphics device.');
        }

        this._id = ++sharedSkinPoseId;

        /**
         * The borrowed source skin instance. Never modified or destroyed by this pose.
         *
         * @type {SkinInstance}
         * @readonly
         */
        this._source = sourceSkinInstance;

        /**
         * The borrowed skin (strictly shared with every compatible consumer mesh).
         *
         * @type {import('./skin.js').Skin}
         * @readonly
         */
        this._skin = skin;

        /**
         * The borrowed resolved bone nodes.
         *
         * @type {GraphNode[]}
         * @readonly
         */
        this._bones = bones;

        /**
         * The borrowed inverse bind pose matrices.
         *
         * @type {Mat4[]}
         * @readonly
         */
        this._inverseBindPose = inverseBindPose;

        this._device = skin.device;

        const numBones = inverseBindPose.length;

        // Owned world-space skin matrices: bone.world * inverseBind
        this._matrices = [];
        for (let i = 0; i < numBones; i++) {
            this._matrices[i] = new Mat4();
        }

        // Texture layout identical to SkinInstance: 3 RGBA32F texels per bone, width rounded up
        // to a multiple of 3 so the shader's integer bone row math is unchanged.
        const numPixels = numBones * 3;
        let width = Math.ceil(Math.sqrt(numPixels));
        width = math.roundUp(width, 3);
        const height = Math.ceil(numPixels / width);

        this._boneTexture = new Texture(this._device, {
            width: width,
            height: height,
            format: PIXELFORMAT_RGBA32F,
            mipmaps: false,
            minFilter: FILTER_NEAREST,
            magFilter: FILTER_NEAREST,
            name: `shared-skin-pose-${this._id}`
        });

        // The locked array is the texture's own pixel storage and is retained as the owned palette
        // snapshot, exactly as SkinInstance does with its matrixPalette.
        this._matrixPalette = this._boneTexture.lock({ mode: TEXTURELOCK_READ });
        this._boneTexture.unlock();

        /**
         * MeshInstances currently borrowing this pose.
         *
         * @type {Set<MeshInstance>}
         * @private
         */
        this._consumers = new Set();

        /** @private */
        this._destroyed = false;

        /**
         * Renderer CPU round token ({@link Renderer._skinUpdateIndex}) the snapshot was last
         * computed for; -1 until the first CPU preparation.
         *
         * @type {number}
         * @private
         */
        this._cpuRound = -1;

        /**
         * Monotonic id of the published CPU snapshot.
         *
         * @type {number}
         * @private
         */
        this._snapshotVersion = 0;

        /**
         * Snapshot version currently uploaded to the owned texture.
         *
         * @type {number}
         * @private
         */
        this._uploadedVersion = 0;

        /**
         * Whether at least one CPU round has published a snapshot.
         *
         * @type {boolean}
         * @private
         */
        this._prepared = false;

        /**
         * Lightweight counters of the real work performed by this pose. Tests and diagnostics use
         * them to prove a pose with many consumers evaluates and uploads each bone once per round.
         *
         * @type {{boneEvaluations: number, snapshotPublishes: number, uploads: number, binds: number}}
         */
        this.stats = {
            boneEvaluations: 0,
            snapshotPublishes: 0,
            uploads: 0,
            binds: 0
        };

        Debug.trace?.(`SharedSkinPose #${this._id} created with ${numBones} bones`);
    }

    /**
     * The borrowed source skin instance.
     *
     * @type {SkinInstance}
     * @readonly
     */
    get source() {
        return this._source;
    }

    /**
     * The borrowed skin. Every consumer mesh must reference this exact skin object.
     *
     * @type {import('./skin.js').Skin}
     * @readonly
     */
    get skin() {
        return this._skin;
    }

    /**
     * The borrowed resolved bone nodes.
     *
     * @type {GraphNode[]}
     * @readonly
     */
    get bones() {
        return this._bones;
    }

    /**
     * The borrowed inverse bind pose matrices.
     *
     * @type {Mat4[]}
     * @readonly
     */
    get inverseBindPose() {
        return this._inverseBindPose;
    }

    /**
     * Alias of {@link SharedSkinPose#inverseBindPose}.
     *
     * @type {Mat4[]}
     * @readonly
     */
    get inverseBind() {
        return this._inverseBindPose;
    }

    /**
     * Owned array of world-space skin matrices, one per bone:
     * `matrices[i] = bones[i].getWorldTransform() * skin.inverseBindPose[i]`.
     *
     * @type {Mat4[]}
     * @readonly
     */
    get matrices() {
        return this._matrices;
    }

    /**
     * Owned palette snapshot in the engine's 12-float-per-bone transposed 4x3 row layout consumed
     * by the skinning chunks.
     *
     * @type {Float32Array}
     * @readonly
     */
    get matrixPalette() {
        return this._matrixPalette;
    }

    /**
     * Owned RGBA32F nearest-filtered palette texture bound as `texture_poseMap`.
     *
     * @type {Texture}
     * @readonly
     */
    get boneTexture() {
        return this._boneTexture;
    }

    /**
     * Number of bones in the borrowed skeleton.
     *
     * @type {number}
     * @readonly
     */
    get boneCount() {
        return this._inverseBindPose.length;
    }

    /**
     * True once the pose has been destroyed.
     *
     * @type {boolean}
     * @readonly
     */
    get destroyed() {
        return this._destroyed;
    }

    /**
     * Number of mesh instances currently borrowing this pose.
     *
     * @type {number}
     * @readonly
     */
    get consumerCount() {
        return this._consumers.size;
    }

    /**
     * Register a borrowing consumer. Called by {@link MeshInstance#setSharedSkinPose}.
     *
     * @param {MeshInstance} meshInstance - The consumer.
     * @ignore
     */
    _addConsumer(meshInstance) {
        if (this._destroyed) {
            throw new Error('Cannot attach a MeshInstance to a destroyed SharedSkinPose.');
        }
        this._consumers.add(meshInstance);
    }

    /**
     * Release a borrowing consumer. Called by {@link MeshInstance#setSharedSkinPose} and
     * {@link MeshInstance#destroy}.
     *
     * @param {MeshInstance} meshInstance - The consumer.
     * @ignore
     */
    _removeConsumer(meshInstance) {
        this._consumers.delete(meshInstance);
    }

    /**
     * CPU stage of a update round: evaluate every bone once (`bone.world * inverseBind`) and
     * publish the owned 12-float palette snapshot. Repeated calls with the same round token are
     * no-ops, which makes multiple consumers of one pose in a single CPU update share one eval.
     *
     * @param {number} roundIndex - The renderer's current skin update index.
     * @ignore
     */
    prepareCpu(roundIndex) {

        if (this._destroyed) {
            throw new Error('Cannot prepare a destroyed SharedSkinPose.');
        }

        if (this._cpuRound === roundIndex) {
            return;
        }
        this._cpuRound = roundIndex;

        const bones = this._bones;
        const inverseBindPose = this._inverseBindPose;
        const matrices = this._matrices;
        const mp = this._matrixPalette;
        const count = bones.length;

        for (let i = 0; i < count; i++) {

            const boneWorld = bones[i].getWorldTransform();

            // The shared palette is world space: bone world × inverse bind. This is the single
            // matrix multiplication per bone per CPU round; no draw root is involved.
            const m = matrices[i];
            m.mulAffine2(boneWorld, inverseBindPose[i]);

            const pe = m.data;
            const base = i * 12;

            // Copy the matrix into the palette in the transposed 4x3 row layout, identical to
            // SkinInstance#updateMatrixPalette so the existing skin chunks read it unchanged.
            mp[base] = pe[0];
            mp[base + 1] = pe[4];
            mp[base + 2] = pe[8];
            mp[base + 3] = pe[12];
            mp[base + 4] = pe[1];
            mp[base + 5] = pe[5];
            mp[base + 6] = pe[9];
            mp[base + 7] = pe[13];
            mp[base + 8] = pe[2];
            mp[base + 9] = pe[6];
            mp[base + 10] = pe[10];
            mp[base + 11] = pe[14];

            this.stats.boneEvaluations++;
        }

        this._snapshotVersion++;
        this._prepared = true;
        this.stats.snapshotPublishes++;
    }

    /**
     * GPU stage: upload the latest published snapshot to the owned texture exactly once per CPU
     * round. If the pose has never been CPU-prepared this throws instead of binding an empty
     * palette. Safe to call from batched GPU preparation and directly from
     * {@link Renderer#setSkinning}; the second caller finds the current snapshot already uploaded.
     *
     * @ignore
     */
    ensureGpuUploaded() {

        if (this._destroyed) {
            throw new Error('Cannot bind a destroyed SharedSkinPose.');
        }
        if (!this._prepared) {
            throw new Error('SharedSkinPose has not been CPU-prepared; call Renderer.updateCpuSkinMatrices (or Renderer.beginFrame) before GPU preparation or binding.');
        }

        if (this._uploadedVersion !== this._snapshotVersion) {
            this._boneTexture.upload();
            this._uploadedVersion = this._snapshotVersion;
            this.stats.uploads++;
        }
    }

    /**
     * Count an actual texture binding of this pose, performed by {@link Renderer#setSkinning}.
     *
     * @ignore
     */
    noteBind() {
        this.stats.binds++;
    }

    /**
     * Release the owned palette texture. The pose keeps working while consumers remain; callers
     * must detach every consumer first (via {@link MeshInstance#setSharedSkinPose}(null) or
     * {@link MeshInstance#destroy}). Calling destroy repeatedly is safe and releases the texture
     * only once. The borrowed source skin instance, its resources and any other pose are never
     * destroyed.
     */
    destroy() {

        if (this._destroyed) {
            return;
        }

        if (this._consumers.size > 0) {
            throw new Error(`Cannot destroy SharedSkinPose #${this._id} while it still has ${this._consumers.size} consumer(s); detach them with MeshInstance.setSharedSkinPose(null) first.`);
        }

        this._destroyed = true;

        if (this._boneTexture) {
            this._boneTexture.destroy();
            this._boneTexture = null;
        }
        this._matrixPalette = null;
        this._matrices.length = 0;
    }
}

export { SharedSkinPose };
