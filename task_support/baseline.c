#include <ebur128.h>
#include <math.h>
#include <stdio.h>
int main(void) {
    ebur128_state *m=ebur128_init(2,48000,EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
    if (!m) return 1;
    float buf[960];
    for (int j=0;j<120;++j) {
        for (int i=0;i<480;++i) {
            buf[2*i]=0.2*sin((j*480+i)*6.283185307179586/48);
            buf[2*i+1]=buf[2*i]/2;
        }
        if (ebur128_add_frames_float(m,buf,480) != EBUR128_SUCCESS) return 2;
    }
    double loud,peak;
    if (ebur128_loudness_global(m,&loud) || ebur128_true_peak(m,0,&peak)) return 3;
    if (!(loud>-30 && loud<-12 && peak>0.19 && peak<0.22)) return 4;
    double before, after, after_peak;
    if (ebur128_loudness_momentary(m, &before) ||
        ebur128_set_channel(m, 0, EBUR128_LEFT_SURROUND) ||
        ebur128_loudness_momentary(m, &after) ||
        ebur128_true_peak(m, 0, &after_peak)) return 5;
    const double delta = 10.0 * log10((1.41 + 0.25) / 1.25);
    if (fabs(after - before - delta) > 1e-7 || after_peak != peak)
        return 6;
    ebur128_destroy(&m);
    puts("ROLE_SOURCE momentary_old_frames_reweighted=1 true_peak_same=1");
    puts("BASELINE_OK");
}
