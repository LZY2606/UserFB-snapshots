#include <stdio.h>
#include <chrono>
#include "model.h"

int main( int argc , char **argv ) {
  init();

  Totals t0 = reductions(state);
  monitor_init(state);
  if (output_freq >= 0) output(state,etime);

  auto c1 = std::chrono::steady_clock::now();
  while (etime < sim_time) {
    if (etime + dt > sim_time) { dt = sim_time - etime; }
    perform_timestep(state,state_tmp,flux,hvflux,tend,dt);
    etime = etime + dt;
    output_counter = output_counter + dt;
    if (output_freq >= 0 && output_counter >= output_freq) {
      output_counter = output_counter - output_freq;
      output(state,etime);
    }
  }
  auto c2 = std::chrono::steady_clock::now();
  printf( "CPU Time: %lf sec\n" , std::chrono::duration<double>(c2-c1).count() );

  Totals t1 = reductions(state);
  printf( "d_mass: %le\n" , (t1.mass - t0.mass)/t0.mass );
  printf( "d_rhot: %le\n" , (t1.rhot - t0.rhot)/t0.rhot );
  printf( "d_te:   %le\n" , (t1.te   - t0.te  )/t0.te   );
  monitor_report();

  finalize();
  return 0;
}
