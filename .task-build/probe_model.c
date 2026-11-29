/* scratch: full independent model, validated against production (dev only) */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/global.h"
#include "xvidcore/src/motion/gmc.h"
#include "xvidcore/src/image/image.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- independent integer model ---------- */
static int m_log2bin(uint32_t v){int n=0;while(v){v>>=1;n++;}return n;}
static int m_rdiv(int a,int b){return (a>0? a+(b>>1) : a-(b>>1))/b;}
static int m_rshift(int a,int b){return a>0 ? (a+(1<<(b-1)))>>b : (a+(1<<(b-1))-1)>>b;}

typedef struct {
  int n, acc, rho, sW,sH;
  int dU[2],dV[2],Uo,Vo,Uco,Vco;
} M;

static void m_generate(int np,int acc,const WARPPOINTS *p,int W,int H,M*m){
  memset(m,0,sizeof *m);
  m->acc=acc; m->rho=3-acc; m->sW=W<<4; m->sH=H<<4;
  int n=np;
  if(n<2 || (p->duv[2].x==0&&p->duv[2].y==0&&p->duv[1].x==0&&p->duv[1].y==0)){
    if(n<2 || (p->duv[1].x==0&&p->duv[1].y==0)){
      if(n<1 || (p->duv[0].x==0&&p->duv[0].y==0)) n=0; else n=1;
    } else n=2;
  }
  m->n=n;
  if(n<=1){
    if(n==1){
      m->Uo=p->duv[0].x<<acc; m->Vo=p->duv[0].y<<acc;
      m->Uco=((p->duv[0].x>>1)|(p->duv[0].x&1))<<acc;
      m->Vco=((p->duv[0].y>>1)|(p->duv[0].y&1))<<acc;
    }
    return;
  }
  int Alpha=m_log2bin(W-1), Ws=1<<Alpha;
  m->dU[0]=16*Ws + m_rdiv(8*Ws*p->duv[1].x, W);
  m->dV[0]=        m_rdiv(8*Ws*p->duv[1].y, W);
  if(n==2){ m->dU[1]=-m->dV[0]; m->dV[1]=m->dU[0]; }
  else {
    int Beta=m_log2bin(H-1), Hs=1<<Beta;
    m->dU[1]=        m_rdiv(8*Hs*p->duv[2].x, H);
    m->dV[1]=16*Hs + m_rdiv(8*Hs*p->duv[2].y, H);
    if(Beta>Alpha){ m->dU[0]<<=(Beta-Alpha); m->dV[0]<<=(Beta-Alpha); Alpha=Beta; }
    else { m->dU[1]<<=(Alpha-Beta); m->dV[1]<<=(Alpha-Beta); }
  }
  m->dU[0]<<=(16-Alpha-m->rho); m->dU[1]<<=(16-Alpha-m->rho);
  m->dV[0]<<=(16-Alpha-m->rho); m->dV[1]<<=(16-Alpha-m->rho);
  m->Uo=(p->duv[0].x<<(16+acc))+(1<<15);
  m->Vo=(p->duv[0].y<<(16+acc))+(1<<15);
  m->Uco=((p->duv[0].x-1)<<(17+acc))+(1<<17);
  m->Vco=((p->duv[0].y-1)<<(17+acc))+(1<<17);
  m->Uco=(m->Uco+m->dU[0]+m->dU[1])>>2;
  m->Vco=(m->Vco+m->dV[0]+m->dV[1])>>2;
}

/* model reference sample from visible plane, clamping */
static int msamp(const uint8_t *pl,int stride,int x,int y,int w,int h){
  if(x<0)x=0; else if(x>=w)x=w-1;
  if(y<0)y=0; else if(y>=h)y=h-1;
  return pl[y*stride+x];
}
/* production-equivalent bilinear with 4-bit weights and rounding term */
static int m_bilinear(const uint8_t *pl,int stride,int w,int h,
                      int uq,int vq,int sW,int sH,int rho,int rounding){
  (void)sW;(void)sH;(void)rho;
  int x0,fx,y0,fy;
  if(uq<=0){ x0=0; fx=0; }
  else if(uq>= (w<<4)){ x0=w-1; fx=0; }
  else { x0=uq>>4; fx=uq&15; }
  if(vq<=0){ y0=0; fy=0; }
  else if(vq>= (h<<4)){ y0=h-1; fy=0; }
  else { y0=vq>>4; fy=vq&15; }
  int A=msamp(pl,stride,x0,y0,w,h);
  int B=msamp(pl,stride,x0+1,y0,w,h);
  int C=msamp(pl,stride,x0,y0+1,w,h);
  int D=msamp(pl,stride,x0+1,y0+1,w,h);
  int R=128-(rounding<<(2*(3-0))); /* placeholder replaced by caller */
  (void)R;
  return 0;
}
/* caller passes rho explicitly */
static int m_bilin2(const uint8_t *pl,int stride,int w,int h,int uq,int vq,int rho,int rounding){
  int x0,fx,y0,fy;
  if(uq<=0){ x0=0; fx=0; }
  else if(uq>=(w<<4)){ x0=w-1; fx=0; }
  else { x0=uq>>4; fx=uq&15; }
  if(vq<=0){ y0=0; fy=0; }
  else if(vq>=(h<<4)){ y0=h-1; fy=0; }
  else { y0=vq>>4; fy=vq&15; }
  int A=msamp(pl,stride,x0,y0,w,h);
  int B=msamp(pl,stride,x0+1,y0,w,h);
  int C=msamp(pl,stride,x0,y0+1,w,h);
  int D=msamp(pl,stride,x0+1,y0+1,w,h);
  int R=128-(rounding<<(2*rho));
  return (( (16-fx)*(16-fy)*A + fx*(16-fy)*B + (16-fx)*fy*C + fx*fy*D + R ) >> 8);
}

/* model predicted luma pixel for output pixel (X,Y) given warp */
static int m_luma(const M*m,const uint8_t*pl,int stride,int W,int H,int X,int Y,int rounding){
  int uq,vq;
  if(m->n<=1){
    uq=m->Uo + 16*X; vq=m->Vo + 16*Y;
  } else {
    long long U=(long long)m->Uo + (long long)m->dU[1]*Y + (long long)m->dU[0]*X;
    long long V=(long long)m->Vo + (long long)m->dV[1]*Y + (long long)m->dV[0]*X;
    uq=(int)((U>>16)<<m->rho); vq=(int)((V>>16)<<m->rho);
  }
  return m_bilin2(pl,stride,W,H,uq,vq,m->n<=1?(3- (m->acc>3?3:m->acc)):m->rho,rounding);
}
static int m_chroma(const M*m,const uint8_t*pl,int stride,int Wc,int Hc,int Xc,int Yc,int rounding){
  int uq,vq;
  if(m->n<=1){ uq=m->Uco + 16*Xc; vq=m->Vco + 16*Yc; }
  else {
    long long U=(long long)m->Uco + (long long)m->dU[1]*Yc + (long long)m->dU[0]*Xc;
    long long V=(long long)m->Vco + (long long)m->dV[1]*Yc + (long long)m->dV[0]*Xc;
    uq=(int)((U>>16)<<m->rho); vq=(int)((V>>16)<<m->rho);
  }
  return m_bilin2(pl,stride,Wc,Hc,uq,vq,m->n<=1?(3- (m->acc>3?3:m->acc)):m->rho,rounding);
}

static int m_amv_1pt(const M*m,int x,int y,int qpel,int fcode,int *ox,int *oy){
  (void)x;(void)y;
  int vx=m_rshift(m->Uo<<qpel,3), vy=m_rshift(m->Vo<<qpel,3);
  int len=1<<(fcode+4);
  if(vx<-len)vx=-len; else if(vx>=len)vx=len-1;
  if(vy<-len)vy=-len; else if(vy>=len)vy=len-1;
  *ox=vx;*oy=vy;return 0;
}
static void m_amv(const M*m,int x,int y,int qpel,int fcode,int*ox,int*oy){
  if(m->n<=1){ m_amv_1pt(m,x,y,qpel,fcode,ox,oy); return; }
  long long uo=(long long)m->Uo + 16LL*(m->dU[1]*y + m->dU[0]*x);
  long long vo=(long long)m->Vo + 16LL*(m->dV[1]*y + m->dV[0]*x);
  long long vx=0,vy=0;
  for(int j=0;j<16;j++){
    long long U=uo,V=vo; uo+=m->dU[1]; vo+=m->dV[1];
    for(int i=0;i<16;i++){ vx+=(U>>16); U+=m->dU[0]; vy+=(V>>16); V+=m->dV[0]; }
  }
  vx-=(long long)(256*x+120)<<(5+m->acc);
  vy-=(long long)(256*y+120)<<(5+m->acc);
  int mx=m_rshift((int)vx,8+m->acc-qpel);
  int my=m_rshift((int)vy,8+m->acc-qpel);
  int len=1<<(fcode+4);
  if(mx<-len)mx=-len; else if(mx>=len)mx=len-1;
  if(my<-len)my=-len; else if(my>=len)my=len-1;
  *ox=mx;*oy=my;
}

/* ---------- harness ---------- */
static void fill(IMAGE*im,int stride,int W,int H,int Wp,int Hp){
  for(int y=0;y<Hp;y++)for(int x=0;x<Wp;x++){
    int sx=x<W?x:W-1, sy=y<H?y:H-1;
    im->y[y*stride+x]=(uint8_t)((13*sx + 29*sy + 7*sx*sy + 11)&255);
  }
  int Wc=W/2,Hc=H/2,Wcp=Wp/2,Hcp=Hp/2;
  for(int y=0;y<Hcp;y++)for(int x=0;x<Wcp;x++){
    int sx=x<Wc?x:Wc-1, sy=y<Hc?y:Hc-1;
    im->u[y*(stride/2)+x]=(uint8_t)((31*sx + 17*sy + 3)&255);
    im->v[y*(stride/2)+x]=(uint8_t)((5*sx + 23*sy + 101)&255);
  }
}

int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  if(xvid_global(NULL,XVID_GBL_INIT,&g,NULL)){puts("init");return 1;}
  int W=40,H=26; /* neither power of two */
  int mbw=(W+15)/16, mbh=(H+15)/16;
  int ew=16*mbw+2*EDGE_SIZE, eh=16*mbh+2*EDGE_SIZE;
  IMAGE ref; image_create(&ref,ew,eh);
  fill(&ref,ew,W,H,16*mbw,16*mbh); image_setedges(&ref,ew,eh,W,H,74);
  IMAGE out; image_create(&out,ew,eh);
  int bad=0,cases=0;

  struct { int np; int acc; int d[6]; int rounding; int qpel; int fcode; } T[] = {
    {1,0,{1,2,0,0,0,0},0,0,2}, {1,1,{-3,1,0,0,0,0},1,0,2},
    {1,2,{5,-7,0,0,0,0},0,1,3}, {1,3,{2,3,0,0,0,0},1,0,1},
    {1,3,{-1,-2,0,0,0,0},0,0,0},
    {2,0,{1,-2,4,3,0,0},0,0,2}, {2,1,{-2,1,3,-4,0,0},1,0,2},
    {2,2,{2,2,-5,1,0,0},0,1,2}, {2,3,{3,-1,2,5,0,0},1,0,1},
    {3,0,{1,1,3,2,-2,1},0,0,2}, {3,1,{-1,2,2,-3,4,-1},1,0,2},
    {3,2,{2,-2,4,1,1,3},0,1,2}, {3,3,{-3,1,-2,4,3,-2},1,0,1},
    {0,0,{0,0,0,0,0,0},0,0,2}, {0,2,{0,0,0,0,0,0},1,0,2},
    /* strong negative translation to force negative coords and edge replication */
    {1,2,{-9,-6,0,0,0,0},0,0,2}, {1,3,{-40,-25,0,0,0,0},1,0,1},
    {1,3,{1,-1,0,0,0,0},1,0,1},
    {1,0,{20,-18,0,0,0,0},0,0,0}, {1,1,{45,30,0,0,0,0},1,0,1},
    {2,1,{-6,3,2,-5,0,0},0,0,2}, {3,1,{2,-4,-3,2,5,-3},1,0,2},
    {3,0,{-5,-5,6,1,-2,7},0,1,2}, {2,3,{4,4,-3,3,0,0},1,0,2},
  };
  for(unsigned t=0;t<sizeof(T)/sizeof(T[0]);t++){
    WARPPOINTS wp; memset(&wp,0,sizeof wp);
    wp.duv[0].x=T[t].d[0]; wp.duv[0].y=T[t].d[1];
    wp.duv[1].x=T[t].d[2]; wp.duv[1].y=T[t].d[3];
    wp.duv[2].x=T[t].d[4]; wp.duv[2].y=T[t].d[5];
    NEW_GMC_DATA d; generate_GMCparameters(T[t].np,T[t].acc,&wp,W,H,&d);
    M m; m_generate(T[t].np,T[t].acc,&wp,W,H,&m);
    int param_bad = (d.Uo!=m.Uo||d.Vo!=m.Vo||d.Uco!=m.Uco||d.Vco!=m.Vco||d.num_wp!=m.n||d.accuracy!=m.acc);
    if(m.n>=2) param_bad |= (d.dU[0]!=m.dU[0]||d.dU[1]!=m.dU[1]||d.dV[0]!=m.dV[0]||d.dV[1]!=m.dV[1]);
    if(param_bad){
      printf("PARAM mismatch t=%u np=%d acc=%d d[%d,%d,%d,%d,%d,%d] prod(%d,%d,%d,%d) model(%d,%d,%d,%d) n %d/%d\n",
        t,T[t].np,T[t].acc,T[t].d[0],T[t].d[1],T[t].d[2],T[t].d[3],T[t].d[4],T[t].d[5],
        d.dU[0],d.dU[1],d.dV[0],d.dV[1],m.dU[0],m.dU[1],m.dV[0],m.dV[1],d.num_wp,m.n);
      bad++;
    }
    /* production image with amv */
    MACROBLOCK mbs[64]; memset(mbs,0,sizeof mbs);
    generate_GMCimage(&d,&ref,mbw,mbh,d.sW/16? ew:ew,ew/2,T[t].fcode,T[t].qpel,0,T[t].rounding,mbs,&out);
    for(int mbj=0;mbj<mbh;mbj++)for(int mbi=0;mbi<mbw;mbi++){
      for(int j=0;j<16;j++)for(int i=0;i<16;i++){
        int X=16*mbi+i, Y=16*mbj+j;
        if(X>=W||Y>=H) continue;
        int exp=m_luma(&m,ref.y,ew,W,H,X,Y,T[t].rounding);
        int got=out.y[(16*mbj+j)*ew + 16*mbi+i];
        if(exp!=got){ if(bad<10)printf("LUMA t=%u mb(%d,%d) px(%d,%d) exp=%d got=%d\n",t,mbi,mbj,i,j,exp,got); bad++; }
      }
      for(int j=0;j<8;j++)for(int i=0;i<8;i++){
        int Xc=8*mbi+i, Yc=8*mbj+j;
        if(Xc>=W/2||Yc>=H/2) continue;
        int eu=m_chroma(&m,ref.u,ew/2,W/2,H/2,Xc,Yc,T[t].rounding);
        int ev=m_chroma(&m,ref.v,ew/2,W/2,H/2,Xc,Yc,T[t].rounding);
        int gu=out.u[(8*mbj+j)*(ew/2)+8*mbi+i], gv=out.v[(8*mbj+j)*(ew/2)+8*mbi+i];
        if(eu!=gu){ if(bad<10)printf("CHRU t=%u mb(%d,%d) px(%d,%d) exp=%d got=%d\n",t,mbi,mbj,i,j,eu,gu); bad++; }
        if(ev!=gv){ if(bad<10)printf("CHRV t=%u mb(%d,%d) px(%d,%d) exp=%d got=%d\n",t,mbi,mbj,i,j,ev,gv); bad++; }
      }
      int ex,ey; m_amv(&m,mbi,mbj,T[t].qpel,T[t].fcode,&ex,&ey);
      if(ex!=mbs[mbj*mbw+mbi].amv.x||ey!=mbs[mbj*mbw+mbi].amv.y){
        if(bad<10)printf("AMV t=%u mb(%d,%d) exp=%d,%d got=%d,%d\n",t,mbi,mbj,ex,ey,mbs[mbj*mbw+mbi].amv.x,mbs[mbj*mbw+mbi].amv.y);
        bad++;
      }
    }
    cases++;
  }
  printf("cases=%d bad=%d\n",cases,bad);
  image_destroy(&ref,ew,eh); image_destroy(&out,ew,eh);
  return bad!=0;
}
