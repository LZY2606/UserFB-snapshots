#define OGT_VOX_IMPLEMENTATION
#define OGT_VOXEL_MESHIFY_IMPLEMENTATION
#include "ogt_vox.h"
#include "ogt_voxel_meshify.h"
#include <cassert>
#include <cstdio>
int main() {
 ogt_vox_keyframe_model keys[]={{0,3},{4,8}};
 ogt_vox_instance object={}; object.model_anim.keyframes=keys; object.model_anim.num_keyframes=2;
 assert(ogt_vox_sample_instance_model(&object,3)==3 && ogt_vox_sample_instance_model(&object,4)==8);
 ogt_voxel_meshify_context ctx={};
 ogt_mesh_rgba palette[256]={}; palette[1]={255,0,0,255};
 const uint8_t voxes[]={1,1};
 ogt_mesh *mesh=ogt_mesh_from_paletted_voxels_greedy(&ctx,voxes,2,1,1,palette);
 assert(mesh && mesh->index_count==36 && mesh->vertex_count==24); ogt_mesh_destroy(&ctx,mesh);
 std::puts("BASELINE_OK model_keyframes=2 greedy_faces=6");
}
