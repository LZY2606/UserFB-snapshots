#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
 const char json[]="{\"asset\":{\"version\":\"2.0\"},\"textures\":[{}],\"materials\":[{\"normalTexture\":{\"index\":0,\"texCoord\":0,\"extensions\":{\"KHR_texture_transform\":{\"texCoord\":1,\"scale\":[-1,2]}}}}]}";
 cgltf_options opt={0};cgltf_data *data=NULL;
 assert(cgltf_parse(&opt,json,strlen(json),&data)==cgltf_result_success);
 const cgltf_texture_view *view=&data->materials[0].normal_texture;
 assert(view->texture==data->textures && view->texcoord==0 && view->has_transform && view->transform.has_texcoord && view->transform.texcoord==1 && view->transform.scale[0]==-1);
 cgltf_free(data);
 puts("BASELINE_OK normal_texture_transform_texcoord=1 signed_scale=-1");
}
