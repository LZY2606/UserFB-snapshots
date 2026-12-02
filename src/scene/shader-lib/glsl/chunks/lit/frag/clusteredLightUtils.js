export default /* glsl */`
// Converts unnormalized direction vector to a cubemap face index [0..5] and uv coordinates within the face in [0..1] range.
// Additionally offset to a tile in atlas within 3x3 subdivision is provided
vec2 getCubemapFaceCoordinates(const vec3 dir, out float faceIndex, out vec2 tileOffset)
{
    vec3 vAbs = abs(dir);
    float ma;
    vec2 uv;
    if (vAbs.z >= vAbs.x && vAbs.z >= vAbs.y) {   // front / back

        faceIndex = dir.z < 0.0 ? 5.0 : 4.0;
        ma = 0.5 / vAbs.z;
        uv = vec2(dir.z < 0.0 ? -dir.x : dir.x, -dir.y);
        tileOffset.x = 2.0;
        tileOffset.y = dir.z < 0.0 ? 1.0 : 0.0;

    } else if(vAbs.y >= vAbs.x) {  // top index 2, bottom index 3

        faceIndex = dir.y < 0.0 ? 3.0 : 2.0;
        ma = 0.5 / vAbs.y;
        uv = vec2(dir.x, dir.y < 0.0 ? -dir.z : dir.z);
        tileOffset.x = 1.0;
        tileOffset.y = dir.y < 0.0 ? 1.0 : 0.0;

    } else {    // left / right

        faceIndex = dir.x < 0.0 ? 1.0 : 0.0;
        ma = 0.5 / vAbs.x;
        uv = vec2(dir.x < 0.0 ? dir.z : -dir.z, -dir.y);
        tileOffset.x = 0.0;
        tileOffset.y = dir.x < 0.0 ? 1.0 : 0.0;

    }
    return uv * ma + 0.5;
}

// converts unnormalized direction vector to a texture coordinate for a cubemap face stored within texture atlas described by the viewport
vec2 getCubemapAtlasCoordinates(const vec3 omniAtlasViewport, float shadowEdgePixels, float shadowTextureResolution, const vec3 dir) {

    float faceIndex;
    vec2 tileOffset;
    vec2 uv = getCubemapFaceCoordinates(dir, faceIndex, tileOffset);

    // move uv coordinates inwards inside to compensate for larger fov when rendering shadow into atlas
    float atlasFaceSize = omniAtlasViewport.z;
    float tileSize = shadowTextureResolution * atlasFaceSize;
    float offset = shadowEdgePixels / tileSize;
    uv = uv * vec2(1.0 - offset * 2.0) + vec2(offset * 1.0);

    // scale uv coordinates to cube face area within the viewport
    uv *= atlasFaceSize;

    // offset into face of the atlas (3x3 grid)
    uv += tileOffset * atlasFaceSize;

    // offset into the atlas viewport
    uv += omniAtlasViewport.xy;

    return uv;
}

#ifdef CLUSTER_SHADOW_FACE_ATLAS

// Selects the cubemap face by the dominant axis and returns the nominal face [0,1]
// coordinates (the standard 90-degree face mapping), together with the engine face index:
// 0:+X, 1:-X, 2:+Y, 3:-Y, 4:+Z, 5:-Z - the same order as the engine face list.
vec2 getFaceAtlasFaceUv(const vec3 dir, out int faceIndex)
{
    vec3 vAbs = abs(dir);
    float ma;
    vec2 uv;
    if (vAbs.z >= vAbs.x && vAbs.z >= vAbs.y) {   // front / back
        faceIndex = dir.z < 0.0 ? 5 : 4;
        ma = 0.5 / vAbs.z;
        uv = vec2(dir.z < 0.0 ? -dir.x : dir.x, -dir.y);
    } else if (vAbs.y >= vAbs.x) {  // top index 2, bottom index 3
        faceIndex = dir.y < 0.0 ? 3 : 2;
        ma = 0.5 / vAbs.y;
        uv = vec2(dir.x, dir.y < 0.0 ? -dir.z : dir.z);
    } else {    // left / right
        faceIndex = dir.x < 0.0 ? 1 : 0;
        ma = 0.5 / vAbs.x;
        uv = vec2(dir.x < 0.0 ? dir.z : -dir.z, -dir.y);
    }
    return uv * ma + 0.5;
}

// Maps a direction to a texture coordinate inside the independently allocated rectangle
// of its selected face. faceRects[face] is vec4(x, y, size, 0) in atlas pixels;
// shadowTextureResolution is the atlas side length R and shadowEdgePixels is e.
// The captured face uses half-angle tan = s / (s - 2e), so the nominal [0,1] face
// coordinate is first inset to e/s + (1 - 2e/s) * uv and then placed into the rect.
// The e-pixel margin keeps PCF taps inside the face rectangle, away from neighbor blocks.
vec2 getFaceAtlasCoordinates(vec4 faceRects[6], float shadowEdgePixels, float shadowTextureResolution, const vec3 dir)
{
    int faceIndex;
    vec2 uv = getFaceAtlasFaceUv(dir, faceIndex);

    vec4 faceRect = faceRects[faceIndex];
    float faceSize = faceRect.z;
    float edge = shadowEdgePixels;

    // inset the nominal face coordinates into the captured (wider) face area
    uv = edge / faceSize + (1.0 - 2.0 * edge / faceSize) * uv;

    // place the face-local coordinate into its independent atlas rectangle
    vec2 rectOrigin = faceRect.xy / shadowTextureResolution;
    vec2 rectSize = vec2(faceSize) / shadowTextureResolution;
    return rectOrigin + uv * rectSize;
}

#endif
`;
