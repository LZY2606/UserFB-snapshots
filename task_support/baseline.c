#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define N 32768
static ogg_packet packets[2048]; static int count;
static void save(ogg_packet *p){ assert(count<2048); packets[count]=*p;packets[count].packet=malloc(p->bytes);assert(packets[count].packet);memcpy(packets[count].packet,p->packet,p->bytes);count++; }
int main(void){
 vorbis_info vi;vorbis_comment vc;vorbis_dsp_state enc,dec;vorbis_block eb,db;ogg_packet h[3],op;
 vorbis_info_init(&vi);assert(vorbis_encode_init_vbr(&vi,2,48000,.4f)==0);vorbis_comment_init(&vc);assert(vorbis_analysis_init(&enc,&vi)==0);assert(vorbis_block_init(&enc,&eb)==0);
 assert(vorbis_analysis_headerout(&enc,&vc,&h[0],&h[1],&h[2])==0);for(int i=0;i<3;i++)save(h+i);
 for(int base=0;base<N;base+=256){float **pcm=vorbis_analysis_buffer(&enc,256);for(int j=0;j<256;j++){int t=base+j;pcm[0][j]=(float)(.25*sin(t*.031)+(t%2048==0?.5:0));pcm[1][j]=(float)(.2*cos(t*.047));}assert(vorbis_analysis_wrote(&enc,256)==0);while(vorbis_analysis_blockout(&enc,&eb)==1){assert(vorbis_analysis(&eb,0)==0);assert(vorbis_bitrate_addblock(&eb)==0);while(vorbis_bitrate_flushpacket(&enc,&op))save(&op);}}
 assert(vorbis_analysis_wrote(&enc,0)==0);while(vorbis_analysis_blockout(&enc,&eb)==1){assert(vorbis_analysis(&eb,0)==0);assert(vorbis_bitrate_addblock(&eb)==0);while(vorbis_bitrate_flushpacket(&enc,&op))save(&op);}
 vorbis_info di;vorbis_comment dc;vorbis_info_init(&di);vorbis_comment_init(&dc);for(int i=0;i<3;i++)assert(vorbis_synthesis_headerin(&di,&dc,packets+i)==0);assert(vorbis_synthesis_init(&dec,&di)==0);assert(vorbis_block_init(&dec,&db)==0);
 long frames=0;double energy=0;int shortblocks=0,longblocks=0;
 for(int k=3;k<count;k++){assert(vorbis_synthesis(&db,packets+k)==0);if(db.W)longblocks++;else shortblocks++;assert(vorbis_synthesis_blockin(&dec,&db)==0);float **p;int n;while((n=vorbis_synthesis_pcmout(&dec,&p))>0){for(int i=0;i<n;i++)for(int ch=0;ch<2;ch++){assert(isfinite(p[ch][i]));energy+=p[ch][i]*p[ch][i];}frames+=n;assert(vorbis_synthesis_read(&dec,n)==0);}}
 assert(frames==N && energy>100 && shortblocks>0 && longblocks>0);printf("ROUNDTRIP frames=%ld packets=%d short=%d long=%d energy=%.3f\n",frames,count-3,shortblocks,longblocks,energy);
 int accepted=0;for(int k=3;k<count&&!accepted;k++){for(long cut=1;cut<packets[k].bytes;cut++){ogg_packet t=packets[k];t.bytes=cut;if(vorbis_synthesis(&db,&t)==0){accepted=1;printf("LEGACY_PARTIAL_ACCEPT packet=%d bytes=%ld full=%ld\n",k-3,cut,packets[k].bytes);break;}}}assert(accepted);puts("BASELINE_COMPLETE");
 vorbis_block_clear(&db);vorbis_dsp_clear(&dec);vorbis_comment_clear(&dc);vorbis_info_clear(&di);vorbis_block_clear(&eb);vorbis_dsp_clear(&enc);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);for(int i=0;i<count;i++)free(packets[i].packet);return 0;
}
