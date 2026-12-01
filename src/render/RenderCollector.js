import { SceneData } from './SceneData.js';
import { LightingData } from './LightingData.js';
import { RenderStates } from './RenderStates.js';
import { RenderQueue } from './RenderQueue.js';
import { Sphere } from '../math/Sphere.js';
import { Box3 } from '../math/Box3.js';

/** Maximum number of ReflectionVolume candidates stored for one renderable. */
const MAX_REFLECTION_CANDIDATES = 4;

/**
 * RenderCollector traverses the scene graph and collects all necessary rendering information.
 * It manages scene data, lighting data, and per-camera render states/queues.
 */
class RenderCollector {

	/**
	 * Creates a new RenderCollector instance.
	 * In most cases, RenderCollector does not need to be created manually,
	 * as Scene will automatically create one. See {@link Scene#collector}.
	 */
	constructor() {
		// collects scene and lighting data for single scene

		this.sceneData = new SceneData();
		this.lightingData = new LightingData();

		// collects render states and render queues for each camera

		this._renderStatesMap = new WeakMap();
		this._renderQueueMap = new WeakMap();

		// internal states

		this._lightingNeedsUpdate = true;
		this._skeletonVersion = 1;

		/**
		 * Whether local reflection volumes take part in collection.
		 * ReflectionProbe temporarily disables this while capturing its cubemap,
		 * and restores it afterwards (even when rendering throws).
		 * @type {boolean}
		 * @default true
		 */
		this.localReflectionEnabled = true;

		// ReflectionVolume nodes found during the current traversal.

		this._reflectionVolumes = [];

		// Reusable scratch objects.

		this._meshWorldBox = new Box3();
		this._volumeWorldBox = new Box3();
		this._candidateList = [];

		const _boundingSphere = new Sphere();

		/**
		 * Visibility checking function called during scene traversal.
		 * Determines whether an object should be included in the render queue.
		 * Can be overridden to implement custom culling logic (LOD, distance, etc.).
		 * @param {Object3D} object - The object to test for visibility.
		 * @param {Camera} camera - The camera to test against.
		 * @returns {boolean} True if the object should be rendered, false to cull it.
		 * @type {Function}
		 * @example
		 * // Custom visibility check that always returns true
		 * collector.checkVisibility = function(object, camera) {
		 *     return true;
		 * };
		 */
		this.checkVisibility = function(object, camera) {
			if (!object.renderable) {
				return false;
			}

			if (!object.frustumCulled || !camera.frustumCulled) {
				return true;
			}

			_boundingSphere.copy(object.geometry.boundingSphere).applyMatrix4(object.worldMatrix);

			return camera.frustum.intersectsSphere(_boundingSphere);
		};
	}

	/**
	 * Setting this property to `true` indicates the lighting data needs to be updated.
	 * Lighting data updates are triggered by the {@link RenderCollector#traverseAndCollect} method.
	 * @type {boolean}
	 * @default false
	 * @param {boolean} value
	 */
	set lightingNeedsUpdate(value) {
		if (value) {
			this._lightingNeedsUpdate = true;
		}
	}

	/**
	 * Setting this property to `true` indicates all skeletons in the scene should be updated.
	 * Skeleton updates are triggered by the {@link RenderCollector#traverseAndCollect} method.
	 * @type {boolean}
	 * @default false
	 * @param {boolean} value
	 */
	set skeletonNeedsUpdate(value) {
		if (value) {
			this._skeletonVersion++;
		}
	}

	/**
	 * Get the RenderStates for the scene and camera.
	 * If the RenderStates for the camera does not exist, it will be created.
	 * @param {Camera} camera - The render camera.
	 * @returns {RenderStates} The target render states.
	 */
	getRenderStates(camera) {
		let renderStates = this._renderStatesMap.get(camera);
		if (!renderStates) {
			// every camera has its own RenderStates
			// but they share the same scene and lighting data
			renderStates = new RenderStates(this.sceneData, this.lightingData);
			this._renderStatesMap.set(camera, renderStates);
		}
		return renderStates;
	}

	/**
	 * Get the RenderQueue for the scene and camera.
	 * If the RenderQueue for the camera does not exist, it will be created.
	 * @param {Camera} camera - The render camera.
	 * @returns {RenderQueue} The target render queue.
	 */
	getRenderQueue(camera) {
		let renderQueue = this._renderQueueMap.get(camera);
		if (!renderQueue) {
			renderQueue = new RenderQueue();
			this._renderQueueMap.set(camera, renderQueue);
		}
		return renderQueue;
	}

	/**
	 * Traverse the scene and collect all renderable objects, lights and skeletons.
	 * This method will update the RenderQueue and RenderStates for the camera.
	 * @param {Scene} scene - The scene to traverse.
	 * @param {Camera} camera - The camera to collect renderable objects for.
	 * @returns {RenderQueue} The collected render queue.
	 */
	traverseAndCollect(scene, camera) {
		const sceneData = this.sceneData;
		const lightingData = this.lightingData;

		const lightingNeedsUpdate = this._lightingNeedsUpdate;

		const renderQueue = this.getRenderQueue(camera);

		if (lightingNeedsUpdate) {
			lightingData.begin();
		}

		// Refresh the volume list for this traversal in a dedicated pre-pass,
		// so volumes are known even when they are declared after meshes in the graph.

		this._reflectionVolumes.length = 0;
		this._collectReflectionVolumes(scene);

		renderQueue.begin();

		this._traverseAndCollect(scene, camera, renderQueue);

		renderQueue.end();

		if (lightingNeedsUpdate) {
			lightingData.end(sceneData);
			this._lightingNeedsUpdate = false;
		}

		// Since skeletons may be referenced by different mesh,
		// it is necessary to collect skeletons in the scene in order to avoid repeated updates.
		// For IOS platform, we should try to avoid repeated texture updates within one frame,
		// otherwise the performance will be seriously degraded.
		const skeletonVersion = this._skeletonVersion;
		for (const skeleton of _skeletons) {
			// Skeleton version ensures uncollected skeletons will be updated in subsequent frames
			if (skeleton._version !== skeletonVersion) {
				skeleton.updateBones(sceneData);
				skeleton._version = skeletonVersion;
			}
		}
		_skeletons.clear();

		return renderQueue;
	}

	/**
	 * Build the conservative ReflectionVolume candidate snapshot for a mesh.
	 * A volume is kept whenever the mesh world bounding box overlaps the volume
	 * world box, including meshes that merely pierce the box with their center outside.
	 * @param {Object3D} object - The mesh being collected.
	 * @returns {ReflectionVolume[]} The sorted candidate snapshot (may be empty).
	 */
	_collectReflectionCandidates(object) {
		const candidates = this._candidateList;
		candidates.length = 0;

		if (!this.localReflectionEnabled) {
			return candidates;
		}

		const volumes = this._reflectionVolumes;
		if (volumes.length === 0) {
			return candidates;
		}

		// World-space axis aligned box of the mesh.

		const meshBox = this._meshWorldBox;
		meshBox.copy(object.geometry.boundingBox).applyMatrix4(object.worldMatrix);

		for (let i = 0, l = volumes.length; i < l; i++) {
			const volume = volumes[i];

			const volumeBox = this._volumeWorldBox;
			volume.getWorldBox(volumeBox);

			// Conservative AABB overlap test. Boxes touching at a face count as overlap.
			if (intersectsBox(meshBox, volumeBox)) {
				candidates.push(volume);
			}
		}

		if (candidates.length > MAX_REFLECTION_CANDIDATES) {
			// Explicit failure instead of silently dropping probes by center distance.
			throw new RangeError(
				'RenderCollector: mesh "' + (object.name || object.id) + '" overlaps ' +
				candidates.length + ' ReflectionVolumes, but at most ' +
				MAX_REFLECTION_CANDIDATES + ' are supported.'
			);
		}

		// Deterministic order, shared by the CPU collection and the shader uniforms.
		candidates.sort(function(a, b) {
			return a.id - b.id;
		});

		return candidates;
	}

	/**
	 * Pre-pass that gathers all visible, still attached ReflectionVolume nodes.
	 * @param {Object3D} object
	 */
	_collectReflectionVolumes(object) {
		if (!object.visible) {
			return;
		}

		if (object.isReflectionVolume && object.parent !== null) {
			this._reflectionVolumes.push(object);
		}

		const children = object.children;
		for (let i = 0, l = children.length; i < l; i++) {
			this._collectReflectionVolumes(children[i]);
		}
	}

	_traverseAndCollect(object, camera, renderQueue) {
		if (!object.visible) {
			return;
		}

		if (object.isMesh) {
			if (this.checkVisibility(object, camera)) {
				const reflectionCandidates = this._collectReflectionCandidates(object);
				renderQueue.push(object, camera, reflectionCandidates);
				if (object.skeleton) {
					_skeletons.add(object.skeleton);
				}
			}
		} else if (object.isLight) {
			this.lightingData.collect(object);
		}

		const children = object.children;
		for (let i = 0, l = children.length; i < l; i++) {
			this._traverseAndCollect(children[i], camera, renderQueue);
		}
	}

}

const _skeletons = new Set();

// Axis aligned box overlap test, inclusive of touching faces.
function intersectsBox(a, b) {
	if (a.isEmpty() || b.isEmpty()) {
		return false;
	}

	if (a.max.x < b.min.x || a.min.x > b.max.x) return false;
	if (a.max.y < b.min.y || a.min.y > b.max.y) return false;
	if (a.max.z < b.min.z || a.min.z > b.max.z) return false;

	return true;
}

export { RenderCollector, MAX_REFLECTION_CANDIDATES };
