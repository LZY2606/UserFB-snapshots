#include "miniaudio.h"
#include <math.h>
#include <stdio.h>
int main(void) {
  const float pcm[]={0.125f,-0.125f,0.5f,-0.5f};
  float out[4]={0}; ma_node_graph graph; ma_audio_buffer_ref src;
  ma_node_graph_config gc=ma_node_graph_config_init(2); ma_uint64 count=0;
  if (ma_audio_buffer_ref_init(ma_format_f32,2,pcm,2,&src)!=MA_SUCCESS ||
      ma_node_graph_init(&gc,0,&graph)!=MA_SUCCESS) return 1;
  ma_data_source_node_config dc=ma_data_source_node_config_init((ma_data_source*)&src);
  ma_data_source_node node;
  if (ma_data_source_node_init(&graph,&dc,0,&node)!=MA_SUCCESS ||
      ma_node_attach_output_bus(&node,0,ma_node_graph_get_endpoint(&graph),0)!=MA_SUCCESS ||
      ma_node_graph_read_pcm_frames(&graph,out,2,&count)!=MA_SUCCESS || count!=2) return 2;
  for (int i=0;i<4;i++) if(fabsf(out[i]-pcm[i])>1e-7) return 3;
  ma_data_source_node_uninit(&node,0); ma_node_graph_uninit(&graph,0);
  puts("MA_GRAPH_STEREO_OK"); return 0;
}
