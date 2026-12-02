#include "ufbx.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

int main(void)
{
    ufbx_error error;
    ufbx_geometry_cache *cache = ufbx_load_geometry_cache(
        "data/caches/sine_mxsf_regular/cache.xml", NULL, &error);
    if (!cache) {
        fprintf(stderr, "geometry cache: %.*s\n",
            (int)error.description.length, error.description.data);
        return 1;
    }
    assert(cache->channels.count > 0);
    const ufbx_cache_channel *source = &cache->channels.data[0];
    assert(source->frames.count >= 5);
    ufbx_cache_frame frames[] = {
        source->frames.data[0], source->frames.data[1], source->frames.data[4]
    };
    assert(frames[1].time > frames[0].time);
    assert(frames[2].time - frames[1].time > frames[1].time - frames[0].time);
    ufbx_cache_channel preview = *source;
    preview.frames.data = frames;
    preview.frames.count = 3;

    ufbx_vec3 begin[4], end[4], mid[4];
    assert(ufbx_read_geometry_cache_vec3(&frames[1], begin, 4, NULL) == 4);
    assert(ufbx_read_geometry_cache_vec3(&frames[2], end, 4, NULL) == 4);
    double time = (frames[1].time + frames[2].time) * 0.5;
    assert(ufbx_sample_geometry_cache_vec3(&preview, time, mid, 4, NULL) == 4);
    double maximum_error = 0.0;
    double endpoint_delta = 0.0;
    for (size_t i = 0; i < 4; i++) {
        const double a[] = { begin[i].x, begin[i].y, begin[i].z };
        const double b[] = { end[i].x, end[i].y, end[i].z };
        const double actual[] = { mid[i].x, mid[i].y, mid[i].z };
        for (size_t j = 0; j < 3; j++) {
            maximum_error = fmax(maximum_error, fabs(actual[j] - (a[j]+b[j])*0.5));
            endpoint_delta = fmax(endpoint_delta, fabs(a[j] - b[j]));
        }
    }
    assert(maximum_error < 1e-8 && endpoint_delta > 1e-3);
    printf("BASELINE_OK irregular_times=[%.6f %.6f %.6f] motion=%.5f midpoint_error=%g\n",
        frames[0].time, frames[1].time, frames[2].time, endpoint_delta, maximum_error);
    ufbx_free_geometry_cache(cache);
}
