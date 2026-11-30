import assert from 'node:assert/strict';
import * as mat4 from '../src/mat4.js';
import * as vec3 from '../src/vec3.js';

const projection = mat4.create();
const point = vec3.create();
for (const [build, near, far] of [
    [mat4.perspectiveNO, -1, 1], [mat4.perspectiveZO, 0, 1],
]) {
    build(projection, Math.PI / 3, 1.5, 1, 5);
    vec3.transformMat4(point, [0, 0, -1], projection);
    assert(Math.abs(point[2] - near) < 1e-6);
    vec3.transformMat4(point, [0, 0, -5], projection);
    assert(Math.abs(point[2] - far) < 1e-6);
    const inverse = mat4.invert(mat4.create(), projection);
    vec3.transformMat4(point, [.1, -.2, -3], projection);
    vec3.transformMat4(point, point, inverse);
    assert(Math.abs(point[0] - .1) < 1e-5 && Math.abs(point[2] + 3) < 1e-5);
}
console.log('BASELINE gl-matrix NO=-1,1 ZO=0,1 roundtrip=ok');

const {fromRotationTranslation, create: makePose, multiply, normalize} =
    await import('../src/quat2.js');
const q0 = fromRotationTranslation(makePose(), [0, 0, Math.SQRT1_2, Math.SQRT1_2], [2, 3, 1]);
const q1 = fromRotationTranslation(makePose(), [0, 0, 0, 1], [1, -1, 2]);
const pose = normalize(makePose(), multiply(makePose(), q0, q1));
const transform = mat4.fromQuat2(mat4.create(), pose);
const result = vec3.transformMat4(vec3.create(), [2, 0, 0], transform);
for (const [i, x] of [3, 6, 3].entries()) assert(Math.abs(result[i] - x) < 1e-6);
const flipped = mat4.fromQuat2(mat4.create(), Array.from(pose, x => -x));
assert(Array.from(flipped).every((x, i) => Math.abs(x - transform[i]) < 1e-6));
console.log('RIGID_SOURCE composed_point=3,6,3 antipodal=1');
