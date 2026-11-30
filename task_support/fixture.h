/* Fixed, inspectable AVC inputs. Bit writer for an I_PCM/P-skip
 * scaffold; no reliability production implementation. */
#ifndef TASK_FIXTURE_H
#define TASK_FIXTURE_H
#include <stddef.h>
#include <stdint.h>
#include <assert.h>
typedef struct {unsigned char bytes[8192];size_t bits;} task_bits;
static void ts_put(task_bits *b,unsigned v,unsigned n){
    while(n--){size_t k=b->bits++;assert(k<sizeof(b->bytes)*8);b->bytes[k>>3]|=((v>>n)&1u)<<(7-(k&7));}
}
static void ts_ue(task_bits *b,unsigned v){unsigned n=0,x=v+1,t=x;while(t>>=1)n++;ts_put(b,0,n);ts_put(b,x,n+1);}
static void ts_se(task_bits *b,int v){ts_ue(b,v>0?(unsigned)(2*v-1):(unsigned)(-2*v));}
static void ts_align(task_bits *b){while(b->bits&7)ts_put(b,0,1);}
static void ts_tail(task_bits *b){ts_put(b,1,1);ts_align(b);}
static size_t ts_nal(task_bits *b,unsigned header,unsigned char *out){
    size_t size=(b->bits+7)/8,w=0;unsigned zeros=0;out[w++]=(unsigned char)header;
    for(size_t i=0;i<size;i++){unsigned c=b->bytes[i];if(zeros==2&&c<=3){out[w++]=3;zeros=0;}
        out[w++]=(unsigned char)c;zeros=c==0?zeros+1:0;}return w;
}
static size_t ts_sps(unsigned char *out){
    task_bits b={{0},0};ts_put(&b,66,8);ts_put(&b,0,8);ts_put(&b,10,8);ts_ue(&b,0);
    ts_ue(&b,0);ts_ue(&b,2);ts_ue(&b,2);ts_put(&b,0,1);
    ts_ue(&b,1);ts_ue(&b,1);ts_put(&b,1,1);ts_put(&b,1,1);
    ts_put(&b,0,1);ts_put(&b,0,1);ts_tail(&b);return ts_nal(&b,0x67,out);
}
static size_t ts_pps(unsigned char *out){
    task_bits b={{0},0};ts_ue(&b,0);ts_ue(&b,0);ts_put(&b,0,1);ts_put(&b,0,1);ts_ue(&b,0);
    ts_ue(&b,0);ts_ue(&b,0);ts_put(&b,0,1);ts_put(&b,0,2);
    ts_se(&b,0);ts_se(&b,0);ts_se(&b,0);ts_put(&b,1,1);ts_put(&b,0,1);ts_put(&b,0,1);
    ts_tail(&b);return ts_nal(&b,0x68,out);
}
static size_t ts_picture(unsigned char *out,unsigned frame,unsigned first_mb,unsigned count){
    task_bits b={{0},0};unsigned idr=frame==0;
    ts_ue(&b,first_mb);ts_ue(&b,idr?2:0);ts_ue(&b,0);ts_put(&b,frame,4);
    if(idr){ts_ue(&b,0);ts_put(&b,0,1);ts_put(&b,0,1);}
    else {ts_put(&b,0,1);ts_put(&b,0,1);ts_put(&b,0,1);}
    ts_se(&b,0);ts_ue(&b,1); /* deblock disabled on received macroblocks */
    if(frame==2)ts_ue(&b,count); /* pure P-skip */
    else for(unsigned mb=0;mb<count;mb++){
        if(!idr)ts_ue(&b,0); /* mb_skip_run before I_PCM */
        ts_ue(&b,idr?25:30);ts_align(&b);
        for(unsigned i=0;i<384;i++)ts_put(&b,idr?128:192,8);
    }
    ts_tail(&b);return ts_nal(&b,idr?0x65:0x41,out);
}
/* Index 4 is the second row slice of P1; omit it for the damaged stream. */
static size_t ts_unit(unsigned char *out,unsigned index){
    switch(index){
    case 0:return ts_sps(out);
    case 1:return ts_pps(out);
    case 2:return ts_picture(out,0,0,4);
    case 3:return ts_picture(out,1,0,2);
    case 4:return ts_picture(out,1,2,2);
    default:return ts_picture(out,2,0,4);
    }
}
#endif
