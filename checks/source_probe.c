#include "sokol_gfx.h"
#define SOKOL_SHAPE_IMPL
#include "util/sokol_shape.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    uint8_t vertices[512 * SSHAPE_MAX_VERTEX_SIZE] = {0};
    uint16_t indices[2048] = {0};
    sshape_state_t state = {
        .vertices = { .buffer = { vertices, sizeof vertices } },
        .indices = { .buffer = { indices, sizeof indices } },
    };
    sshape_build_torus(&state, &(sshape_torus_t){ .sides = 8, .rings = 7 });
    assert(state.valid);
    const sshape_element_range_t torus = sshape_element_range(&state);
    assert(torus.base_element == 0 && torus.num_elements == 8 * 7 * 6);
    const size_t torus_vertices = state.vertices.data_size / SSHAPE_MAX_VERTEX_SIZE;
    assert(torus_vertices == (8 + 1) * (7 + 1));
    uint16_t saved_indices[8 * 7 * 6];
    memcpy(saved_indices, indices, sizeof saved_indices);

    sshape_build_cylinder(&state, &(sshape_cylinder_t){ .slices = 6, .stacks = 2 });
    assert(state.valid);
    const sshape_element_range_t cylinder = sshape_element_range(&state);
    assert(cylinder.base_element == torus.num_elements && cylinder.num_elements == 108);
    assert(memcmp(indices, saved_indices, sizeof saved_indices) == 0);
    for (int i = cylinder.base_element; i < cylinder.base_element + cylinder.num_elements; ++i) {
        assert(indices[i] >= torus_vertices);
        assert(indices[i] < state.vertices.data_size / SSHAPE_MAX_VERTEX_SIZE);
    }

    sshape_build_torus(&state, &(sshape_torus_t){ .sides = 4, .rings = 4, .merge = true });
    assert(state.valid);
    const sshape_element_range_t merged = sshape_element_range(&state);
    assert(merged.base_element == cylinder.base_element);
    assert(merged.num_elements == cylinder.num_elements + 4 * 4 * 6);
    assert(sshape_vertex_buffer_desc(&state).data.ptr == vertices);
    assert(sshape_index_buffer_desc(&state).data.ptr == indices);
    puts("baseline ok torus_elements=336 cylinder_elements=108 merged_elements=204");
}
