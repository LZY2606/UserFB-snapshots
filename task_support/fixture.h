#ifndef TASK_RAM_FIXTURE_H
#define TASK_RAM_FIXTURE_H
/* Original test fixture; no FM implementation or target assertions. */
#include "fluidlite.h"
#include <math.h>
#include <stdlib.h>
typedef struct task_fixture {fluid_settings_t* settings;fluid_synth_t* synth;} task_fixture;
static task_fixture task_make_fixture(void){
 task_fixture f={0,0};short data[128];int i,id;fluid_sfont_t* sf;fluid_sample_t* sample;
 f.settings=new_fluid_settings();if(!f.settings)return f;
 fluid_settings_setnum(f.settings,"synth.sample-rate",44100.0);
 fluid_settings_setnum(f.settings,"synth.gain",0.25);
 fluid_settings_setint(f.settings,"synth.polyphony",32);
 f.synth=new_fluid_synth(f.settings);if(!f.synth)return f;
 fluid_synth_set_reverb_on(f.synth,0);fluid_synth_set_chorus_on(f.synth,0);
 sf=fluid_ramsfont_create_sfont();sample=new_fluid_ramsample();if(!sf||!sample){f.synth=NULL;return f;}
 for(i=0;i<128;i++)data[i]=(short)(10000.0*sin(6.283185307179586*i/32.0));
 if(fluid_sample_set_sound_data(sample,data,128,1,60)!=0){f.synth=NULL;return f;}
 if(fluid_ramsfont_add_izone((fluid_ramsfont_t*)sf->data,0,0,sample,0,127)!=0){f.synth=NULL;return f;}
 if(fluid_ramsfont_izone_set_loop((fluid_ramsfont_t*)sf->data,0,0,sample,1,0,-1)!=0){f.synth=NULL;return f;}
 id=fluid_synth_add_sfont(f.synth,sf);if(id<0){f.synth=NULL;return f;}
 if(fluid_synth_program_select(f.synth,0,id,0,0)!=0||fluid_synth_program_select(f.synth,1,id,0,0)!=0)f.synth=NULL;
 return f;
}
static void task_drop_fixture(task_fixture*f){if(f->synth)delete_fluid_synth(f->synth);if(f->settings)delete_fluid_settings(f->settings);}
#endif
