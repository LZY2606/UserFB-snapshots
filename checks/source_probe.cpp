#include <cassert>
#include <cstdint>
#include <cstdio>
#include "source/xatlas/xatlas.h"
int main() {
    auto* atlas=xatlas::Create();
    const float uv[]={0,0,1,0,0,1,3.1f,0,4,0,3.1f,1};
    const uint32_t idx[]={0,1,2,3,4,5};
    xatlas::UvMeshDecl d{};
    d.vertexUvData=uv; d.vertexStride=2*sizeof(float); d.vertexCount=6;
    d.indexData=idx; d.indexCount=6; d.indexFormat=xatlas::IndexFormat::UInt32;
    assert(xatlas::AddUvMesh(atlas,d)==xatlas::AddMeshError::Success);
    xatlas::PackOptions p{};
    p.createImage=true; p.texelsPerUnit=12; p.resolution=32; p.bruteForce=true;
    xatlas::Generate(atlas,xatlas::ChartOptions{},p);
    assert(atlas->chartCount==2 && atlas->meshCount==1 && atlas->image);
    assert(atlas->meshes[0].indexCount==6);
    xatlas::Destroy(atlas);
    std::puts("baseline ok");
}
