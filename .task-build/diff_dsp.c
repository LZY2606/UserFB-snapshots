#include "fluidlite.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static short wave[128];

static fluid_synth_t *make_synth(int method, int fm_route)
{
  fluid_settings_t *st = new_fluid_settings();
  fluid_synth_t *s = new_fluid_synth(st);
  fluid_sfont_t *sf = fluid_ramsfont_create_sfont();
  fluid_ramsfont_t *rf = (fluid_ramsfont_t *)sf->data;
  fluid_sample_t *sm = new_fluid_ramsample();
  int i, id;
  for (i = 0; i < 128; i++) wave[i] = (short)(8000.0 * sin(2.0 * M_PI * i / 32.0));
  fluid_sample_set_sound_data(sm, wave, 128, 1, 60);
  fluid_ramsfont_add_izone(rf, 0, 0, sm, 0, 127);
  fluid_ramsfont_izone_set_loop(rf, 0, 0, sm, 1, 0.0f, 0.0f);
  id = fluid_synth_add_sfont(s, sf);
  fluid_synth_program_select(s, 0, id, 0, 0);
  fluid_synth_set_reverb_on(s, 0);
  fluid_synth_set_chorus_on(s, 0);
  fluid_synth_set_interp_method(s, -1, method);
  if (fm_route) fluid_synth_set_fm_route(s, 15, 0, 24.0); /* empty source -> factor 1 on ch0 */
  fluid_synth_noteon(s, 0, 60, 100);
  return s;
}

int main(void)
{
  int methods[4] = {0, 1, 4, 7};
  const char *nm[4] = {"none", "linear", "4th", "7th"};
  int m;
  for (m = 0; m < 4; m++) {
    fluid_synth_t *a = make_synth(methods[m], 0);   /* original block path */
    fluid_synth_t *b = make_synth(methods[m], 1);   /* FM frame path, scale==1 */
    float La[1024], Ra[1024], Lb[1024], Rb[1024];
    int i; double ml = 0, mr = 0;
    fluid_synth_write_float(a, 1024, La, 0, 1, Ra, 0, 1);
    fluid_synth_write_float(b, 1024, Lb, 0, 1, Rb, 0, 1);
    for (i = 0; i < 1024; i++) {
      double d = fabs((double)La[i]-Lb[i]); if (d>ml) ml=d;
      d = fabs((double)Ra[i]-Rb[i]); if (d>mr) mr=d;
    }
    printf("method=%s maxdiff L=%.3e R=%.3e\n", nm[m], ml, mr);
    delete_fluid_synth(a); delete_fluid_synth(b);
  }
  return 0;
}
