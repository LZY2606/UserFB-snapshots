#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "src/jc_voronoi.h"
int main(void) {
    const jcv_point pts[]={{2,2},{6,2}};
    const jcv_rect rect={{0,0},{8,4}};
    jcv_diagram d={0};
    jcv_diagram_generate(2,pts,&rect,0,&d);
    assert(d.numsites==2);
    const jcv_site *sites=jcv_diagram_get_sites(&d);
    int n=0;
    for(int site=0;site<2;site++) {
        jcv_edge_iter iter;
        jcv_edge e;
        jcv_site_get_edges(&d,&sites[site],&iter);
        while(jcv_edge_next(&iter,&e)) {
            if(e.sites[1]) {
                assert(fabs(e.pos[0].x-4)<1e-5 && fabs(e.pos[1].x-4)<1e-5);
                ++n;
            }
        }
    }
    assert(n==2);
    printf("BASELINE jc_voronoi sites=%d shared_refs=%d split_x=4\n",d.numsites,n);
    jcv_diagram_free(&d);
}
