#include <stdio.h>
#include "webm_fixture.h"
int main(void) {
 struct buffer file={0};struct buffer_io io;nestegg *ctx=NULL;nestegg_packet *pkt=NULL;
 nestegg_audio_params params;unsigned count,track,n;uint64_t ts,duration;int64_t padding;
 unsigned char *data;size_t length;
 assert(original_indexing_main()==0);
 build_av_file(&file,5000000);assert(init_from_buffer(&ctx,&file,&io)==0);
 assert(nestegg_track_count(ctx,&count)==0&&count==2);
 assert(nestegg_track_type(ctx,0)==NESTEGG_TRACK_VIDEO);assert(nestegg_track_codec_id(ctx,1)==NESTEGG_CODEC_OPUS);
 assert(nestegg_track_audio_params(ctx,1,&params)==0);assert(params.codec_delay==6500000&&params.seek_preroll==80000000&&params.rate==48000&&params.channels==2);
 assert(nestegg_track_seek(ctx,0,110000000)==0);
 assert(nestegg_read_packet(ctx,&pkt)==1);assert(nestegg_packet_tstamp(pkt,&ts)==0&&ts==100000000);assert(nestegg_packet_track(pkt,&track)==0&&track==0);nestegg_free_packet(pkt);
 assert(nestegg_read_packet(ctx,&pkt)==1);assert(nestegg_packet_track(pkt,&track)==0&&track==1);
 assert(nestegg_packet_tstamp(pkt,&ts)==0&&ts==100000000);assert(nestegg_packet_count(pkt,&n)==0&&n==2);
 assert(nestegg_packet_data(pkt,0,&data,&length)==0&&length==3&&data[0]==0x98&&data[1]==0x11);
 assert(nestegg_packet_data(pkt,1,&data,&length)==0&&length==3&&data[0]==0x90&&data[1]==0x33);
 assert(nestegg_packet_duration(pkt,&duration)==0&&duration==30000000);
 assert(nestegg_packet_discard_padding(pkt,&padding)==0&&padding==5000000);
 puts("WEBM_BASELINE_OK tracks=2 old_seek_first_ns=100000000 lace_count=2");
 puts("OPUS_CONTAINER_BASELINE_OK delay_ns=6500000 preroll_ns=80000000 block_duration_ns=30000000 padding_ns=5000000");
 nestegg_free_packet(pkt);nestegg_destroy(ctx);buffer_destroy(&file);
 build_repacket_file(&file);assert(init_from_buffer(&ctx,&file,&io)==0);
 assert(nestegg_read_packet(ctx,&pkt)==1);nestegg_free_packet(pkt);
 assert(nestegg_read_packet(ctx,&pkt)==1);assert(nestegg_packet_count(pkt,&n)==0&&n==2);
 assert(nestegg_packet_data(pkt,0,&data,&length)==0&&length==5&&data[0]==0x91&&data[1]==0x11&&data[4]==0x44);
 assert(nestegg_packet_data(pkt,1,&data,&length)==0&&length==5&&data[0]==0x92&&data[1]==1&&data[4]==0x77);
 assert(nestegg_packet_discard_padding(pkt,&padding)==0&&padding==15000000);
 puts("OPUS_FRAMING_BASELINE_OK lace=2 toc=145,146 source_lengths=5,5 padding_ns=15000000");
 nestegg_free_packet(pkt);nestegg_destroy(ctx);buffer_destroy(&file);return 0;
}
