/* scratch probe 4: validate independent model against production */
#include "xvidcore/src/motion/gmc.h"
#include "xvidcore/src/image/image.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* independent model */
static int log2b(uint32_t v){int n=0;while(v){v>>=1;n++;}return n;}
#define RDIVp(a,b) (((a)>0 ? (a) + ((b)>>1) : (a) - ((b)>>1))/(b))
#define RSHIFTp(a,b) ( (a)>0 ? ((a) + (1<<((b)-1)))>>(b) : ((a) + (1<<((b)-1))-1)>>(b))

typedef struct{int n,acc,sW,sH,dU[2],dV[2],Uo,Vo,Uco,Vco;} M;
static void mparams(int np,int acc,const WARPPOINTS*p,int w,int h,M*m){
  m->sW=w<<4;m->sH=h<<4;m->acc=acc;
  int n=np;
  if(n<2||(p->duv[2].x==0&&p->duv[2].y==0&&p->duv[1].x==0&&p->duv[1].y==0)){
    if(n<2||(p->duv[1].x==0&&p->duv[1].y==0)){
      if(n<1||(p->duv[0].x==0&&p->duv[0].y==0))n=0;else n=1;
    }else n=2;
  }
  m->n=n;
  if(n<=1){if(n==1){m->Uo=p->duv[0].x<<acc;m->Vo=p->duv[0].y<<acc;
      m->Uco=((p->duv[0].x>>1)|(p->duv[0].x&1))<<acc;
      m->Vco=((p->duv[0].y>>1)|(p->duv[0].y&1))<<acc;}
    else {m->Uo=m->Vo=m->Uco=m->Vco=0;}
    m->dU[0]=m->dU[1]=m->dV[0]=m->dV[1]=0;return;}
  int rho=3-acc;
  int Alpha=log2b(w-1),Ws=1<<Alpha;
  m->dU[0]=16*Ws+RDIVp(8*Ws*p->duv[1].x,w);
  m->dV[0]=RDIVp(8*Ws*p->duv[1].y,w);
  if(n==2){m->dU[1]=-m->dV[0];m->dV[1]=m->dU[0];}
  else{
    int Beta=log2b(h-1),Hs=1<<Beta;
    m->dU[1]=RDIVp(8*Hs*p->duv[2].x,h);
    m->dV[1]=16*Hs+RDIVp(8*Hs*p->duv[2].y,h);
    if(Beta>Alpha){m->dU[0]<<=(Beta-Alpha);m->dV[0]<<=(Beta-Alpha);Alpha=Beta;Ws=Hs;}
    else{m->dU[1]<<=(Alpha-Beta);m->dV[1]<<=(Alpha-Beta);}
  }
  m->dU[0]<<=(16-Alpha-rho);m->dU[1]<<=(16-Alpha-rho);
  m->dV[0]<<=(16-Alpha-rho);m->dV[1]<<=(16-Alpha-rho);
  m->Uo=(p->duv[0].x<<(16+acc))+(1<<15);
  m->Vo=(p->duv[0].y<<(16+acc))+(1<<15);
  m->Uco=((p->duv[0].x-1)<<(17+acc))+(1<<17);
  m->Vco=((p->duv[0].y-1)<<(17+acc))+(1<<17);
  m->Uco=(m->Uco+m->dU[0]+m->dU[1])>>2;
  m->Vco=(m->Vco+m->dV[0]+m->dV[1])>>2;
}

static int clamp(int v,int lo,int hi){return v<lo?lo:v>hi?hi:v;}
/* visible-plane clamp sampler: model uses visible W/H, not padded */
static int sample(const IMAGE*im,int stride,int x,int y,int w,int h){
  x=clamp(x,0,w-1);y=clamp(y,0,h-1);return im->y[y*stride+x];
}
static int MT(int i){return ((16-i)<<16)+i;}
static int bilin_16(const IMAGE*im,int stride,int w,int h,int px,int py,int qx,int qy){
  /* production fixed point: ri weight on xs, rj on ys, rounder default */
  int ri=MT(qx), rj=MT(qy);
  int a=sample(im,stride,px,py,w,h), b=sample(im,stride,px+1,py,w,h);
  int c=sample(im,stride,px,py+1,w,h), d=sample(im,stride,px+1,py+1,w,h);
  int f0=a|(b<<16); int f1=c|(d<<16);
  f0=(ri*f0)>>16; f1=(ri*f1)&0x0fff0000; f0|=f1;
  int R=(128)<<16;
  return ((rj*f0+R)>>24)&0xff;
}

int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  xvid_global(NULL,XVID_GBL_INIT,&g,NULL);
  int W=40,H=24; int ew=W+2*EDGE_SIZE,eh=H+2*EDGE_SIZE;
  IMAGE ref;image_create(&ref,ew,eh);
  for(int y=0;y<H;y++)for(int x=0;x<W;x++)ref.y[y*ew+x]=(uint8_t)((7*x+13*y+x*y*3)&0xff);
  for(int y=0;y<H/2;y++)for(int x=0;x<W/2;x++){ref.u[y*(ew/2)+x]=(uint8_t)((11*x+5*y)&0xff);ref.v[y*(ew/2)+x]=(uint8_t)((3*x+17*y+9)&0xff);}
  image_setedges(&ref,ew,eh,W,H,0);

  int cases=0,bad=0;
  int accs[4]={0,1,2,3};
  int wps[6][6]={{0,0,0,0,0,0},{0,0,0,3,0,0},{2,-3,5,0,0,0},{0,0,0,0,2,-1},
                 {-3,5,7,2,4,-6},{1,1,3,-2,-2,3}};
  for(int wi=0;wi<6;wi++){
    WARPPOINTS wp;memset(&wp,0,sizeof wp);
    wp.duv[0].x=wps[wi][0];wp.duv[0].y=wps[wi][1];
    wp.duv[1].x=wps[wi][2];wp.duv[1].y=wps[wi][3];
    wp.duv[2].x=wps[wi][4];wp.duv[2].y=wps[wi][5];
    int np=(wi<2)?1:((wi<4)?2:3);
    if(wi==0) np=0; /* zero points: encoded value truncates to 0 */
    for(int ai=0;ai<4;ai++){
      int acc=accs[ai];
      NEW_GMC_DATA d;generate_GMCparameters(np,acc,&wp,W,H,&d);
      M m;mparams(np,acc,&wp,W,H,&m);
      printf("dbg d.Uo=%d m.Uo=%d num_wp d=%d m=%d dU %d/%d %d/%d dV %d/%d %d/%d Uco %d/%d Vco %d/%d\n",d.Uo,m.Uo,d.num_wp,m.n,d.dU[0],m.dU[0],d.dU[1],m.dU[1],d.dV[0],m.dV[0],d.dV[1],m.dV[1],d.Uco,m.Uco,d.Vco,m.Vco);
      if(m.n<2){m.dU[0]=m.dU[1]=m.dV[0]=m.dV[1]=0;}
      if(d.Uo!=m.Uo||d.Vo!=m.Vo||d.Uco!=m.Uco||d.Vco!=m.Vco||
         d.dU[0]!=m.dU[0]||d.dU[1]!=m.dU[1]||d.dV[0]!=m.dV[0]||d.dV[1]!=m.dV[1]||
         d.num_wp!=m.n){
        printf("PARAM MISMATCH wi=%d acc=%d\n",wi,acc);bad++;
      }
      uint8_t out[16*64];
      int xm=1,ym=1; /* MB 1,1 */
      d.predict_16x16(&d,out,ref.y,16,ew,xm,ym,0);
      /* model each dest pixel: coordinate = Uo + 16*(dUy*ym+dUx*xm)? -> production uses (mi,mj) */
      int rho=3-acc;
      int Uo=d.Uo+16*(d.dU[1]*ym+d.dU[0]*xm);
      int Vo=d.Vo+16*(d.dV[1]*ym+d.dV[0]*xm);
      for(int j=0;j<16;j++){
        int U=Uo,V=Vo;Uo+=d.dU[1];Vo+=d.dV[1];
        for(int i=0;i<16;i++){
          int u=(U>>16)<<rho, v=(V>>16)<<rho;U+=d.dU[0];V+=d.dV[0];
          /* visible-plane reference pixel = (u>>4, v>>4) in visible coords */
          int px=u>>4, py=v>>4;
          int qx=(u&15), qy=(v&15);
          if(u> 0 && u <= d.sW){ } else { /* edge replication */ }
          /* Production edge handling with padded reference equals visible clamp,
             but subpixel phase may differ; emulate visible clamp model */
          int val;
          /* Model: clamp px into [0,W-1], py into [0,H-1]; qx,qy from fractional bits
             BUT production clamps u to [0,sW]; need to mirror exactly. */
          if(u>0&&u<=d.sW){px=u>>4;qx=u&15;} else {if(u>d.sW){px=(d.sW>>4);} else px=0; qx=0;}
          if(v>0&&v<=d.sH){py=v>>4;qy=v&15;} else {if(v>d.sH){py=(d.sH>>4);}else py=0;qy=0;}
          val=bilin_16(&ref,ew,W,H,px,py,qx,qy);
          if(val!=out[j*16+i]){
            if(bad<8)printf("mismatch wi=%d acc=%d mb=(1,1) px=%d,%d prod=%d model=%d\n",wi,acc,i,j,out[j*16+i],val);
            bad++;break;
          }
        }
      }
      cases++;
    }
  }
  printf("cases=%d bad=%d\n",cases,bad);
  return 0;
}
