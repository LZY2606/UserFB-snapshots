#ifndef WEBM_FIXTURE_H
#define WEBM_FIXTURE_H
#define main original_indexing_main
#include "../test/indexing.c"
#undef main
static void put_binary(struct buffer *out,uint32_t id,const void *data,size_t n) {
 buffer_put_id(out,id);buffer_put_size(out,n);buffer_put(out,data,n);
}
static void put_av_tracks(struct buffer *out) {
 struct buffer tracks={0},audio={0},params={0};
 const unsigned char head[]={ 'O','p','u','s','H','e','a','d',1,2,56,1,128,187,0,0,0,0,0 };
 const unsigned char rate[]={0x47,0x3b,0x80,0};
 put_track_entry(&tracks,1);
 buffer_put_uint(&audio,ID_TRACK_NUMBER,2);buffer_put_uint(&audio,ID_TRACK_UID,22);
 buffer_put_uint(&audio,ID_TRACK_TYPE,2);buffer_put_string(&audio,ID_CODEC_ID,"A_OPUS");
 put_binary(&audio,0x63a2,head,sizeof head);
 buffer_put_uint(&audio,0x56aa,6500000);buffer_put_uint(&audio,0x56bb,80000000);
 buffer_put_uint(&params,0x9f,2);put_binary(&params,0xb5,rate,sizeof rate);
 buffer_put_master(&audio,0xe1,&params);buffer_put_master(&tracks,ID_TRACK_ENTRY,&audio);
 buffer_put_master(out,ID_TRACKS,&tracks);buffer_destroy(&tracks);buffer_destroy(&audio);buffer_destroy(&params);
}
static void put_av_cluster(struct buffer *out,unsigned time,int64_t padding) {
 struct buffer cluster={0},group={0},block={0};
 const unsigned char video[]={0x81,0,0,0x80,0x10,0x20};
 const unsigned char opus[]={0x82,0,0,0x04,1,0x98,0x11,0x22,0x90,0x33,0x44};
 buffer_put_uint(&cluster,ID_TIMECODE,time);put_binary(&cluster,ID_SIMPLE_BLOCK,video,sizeof video);
 put_binary(&group,0xa1,opus,sizeof opus);buffer_put_uint(&group,0x9b,30);
 /* Store the signed EBML integer as an eight-byte two's-complement value. */
 {unsigned char bytes[8];uint64_t bits=(uint64_t)padding;unsigned i;for(i=0;i<8;i++)bytes[7-i]=(unsigned char)(bits>>(i*8));put_binary(&group,0x75a2,bytes,8);}
 buffer_put_master(&cluster,0xa0,&group);buffer_put_master(out,ID_CLUSTER,&cluster);
 buffer_destroy(&cluster);buffer_destroy(&group);buffer_destroy(&block);
}
static void build_av_file(struct buffer *out,int64_t padding) {
 struct buffer tracks={0},clusters[4]={{0}},cues={0},cue_element={0},segment={0};
 const unsigned times[]={0,50,100,200};unsigned i;uint64_t position;size_t cue_size=0,old_size;
 put_av_tracks(&tracks);for(i=0;i<4;i++)put_av_cluster(&clusters[i],times[i],padding);
 do {
  old_size=cue_size;buffer_clear(&cues);buffer_clear(&cue_element);position=tracks.length+cue_size;
  for(i=0;i<4;i++){
   struct buffer point={0},pos={0};
   buffer_put_uint(&point,ID_CUE_TIME,times[i]);buffer_put_uint(&pos,ID_CUE_TRACK,1);buffer_put_uint(&pos,ID_CUE_CLUSTER_POSITION,position);
   buffer_put_master(&point,ID_CUE_TRACK_POSITIONS,&pos);buffer_put_master(&cues,ID_CUE_POINT,&point);
   position+=clusters[i].length;buffer_destroy(&point);buffer_destroy(&pos);
  }
  buffer_put_master(&cue_element,ID_CUES,&cues);cue_size=cue_element.length;
 } while(cue_size!=old_size);
 buffer_put(&segment,tracks.data,tracks.length);buffer_put(&segment,cue_element.data,cue_element.length);
 for(i=0;i<4;i++)buffer_put(&segment,clusters[i].data,clusters[i].length);
 put_ebml_header(out);buffer_put_master(out,ID_SEGMENT,&segment);
 buffer_destroy(&tracks);for(i=0;i<4;i++)buffer_destroy(&clusters[i]);buffer_destroy(&cues);buffer_destroy(&cue_element);buffer_destroy(&segment);
}
static void build_repacket_file(struct buffer *out) {
 struct buffer tracks={0},cluster={0},group={0},segment={0};
 const unsigned char video[]={0x81,0,0,0x80,0x10,0x20};
 const unsigned char opus[]={0x82,0,0,0x04,1,0x91,0x11,0x22,0x33,0x44,0x92,1,0x55,0x66,0x77};
 put_av_tracks(&tracks);buffer_put_uint(&cluster,ID_TIMECODE,0);
 put_binary(&cluster,ID_SIMPLE_BLOCK,video,sizeof video);
 put_binary(&group,0xa1,opus,sizeof opus);buffer_put_uint(&group,0x9b,40);{const unsigned char padding[]={0,0,0,0,0,0xe4,0xe1,0xc0};put_binary(&group,0x75a2,padding,8);}
 buffer_put_master(&cluster,0xa0,&group);
 buffer_put(&segment,tracks.data,tracks.length);buffer_put_master(&segment,ID_CLUSTER,&cluster);
 put_ebml_header(out);buffer_put_master(out,ID_SEGMENT,&segment);
 buffer_destroy(&tracks);buffer_destroy(&cluster);buffer_destroy(&group);buffer_destroy(&segment);
}
#endif
