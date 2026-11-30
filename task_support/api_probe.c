#include "soundpipe.h"
#include "h/pingpong.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
int main(void){
    sp_data *s;
    sp_pingpong *d;
    assert(sp_create(&s)==0 && sp_pingpong_create(&d)==SP_OK);
    assert(sp_pingpong_init(s,d,8,2.0,0.5)==SP_OK);
    for(int i=0;i<=4;i++){
        SPFLOAT data[2]={i==0 ? 1.0f : 0.0f,0};
        assert(sp_pingpong_compute(s,d,data,data)==SP_OK);
        assert(data[0]==(i==2 ? 1.0f : 0.0f));
        assert(data[1]==(i==4 ? 0.5f : 0.0f));
    }

    assert(sp_pingpong_destroy(&d)==SP_OK);
    assert(sp_pingpong_create(&d)==SP_OK);
    assert(sp_pingpong_init(s,d,6,2.0,0.35)==SP_OK);
    enum { N=18 };
    double hist[N][2]={0};
    for(int i=0;i<N;i++){
        if(i==5) assert(sp_pingpong_change(d,3.5,3)==SP_OK);
        if(i==6) assert(sp_pingpong_change(d,4.5,2)==SP_OK);
        if(i==7) {
            assert(sp_pingpong_change(d,1.5,2)==SP_OK);
            assert(sp_pingpong_change(d,0.5,1)==SP_NOT_OK);
        }
        double lag[2]={i<8?2.0:3.5,i<8?3.5:1.5};
        double weight=i<5?0.0:i<8?(i-4)/3.0:i<10?(i-7)/2.0:1.0;
        SPFLOAT data[2]={i%5==0 ? 0.8f : 0.0f,i%3==2 ? -0.47f : 0.0f};
        double expected[2]={0},incoming[2]={data[0],data[1]};
        for(int channel=0;channel<2;channel++){
            for(int tap=0;tap<2;tap++){
                int a=i-(int)lag[tap];
                double f=lag[tap]-floor(lag[tap]);
                double x=a>=0?hist[a][channel]:0,y=a>0?hist[a-1][channel]:0;
                expected[channel]+=(tap?weight:1-weight)*(x*(1-f)+y*f);
            }
        }
        assert(sp_pingpong_compute(s,d,data,data)==SP_OK);
        for(int channel=0;channel<2;channel++){
            assert(fabs((double)data[channel]-expected[channel])<1e-6);
            hist[i][channel]=incoming[channel]+0.35*expected[1-channel];
        }
    }
    puts("PINGPONG_OK fixed=1 fractional=1 overwrite_queue=1 invalid_preserved=1");
    assert(sp_pingpong_destroy(&d)==SP_OK);
    sp_destroy(&s);
}
