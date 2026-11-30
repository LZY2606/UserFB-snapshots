#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/matrix_decompose.hpp>
#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
    glm::mat4 matrix = glm::recompose(
        glm::vec3(-2, 1, 3), glm::angleAxis(0.5f, glm::vec3(0, 0, 1)),
        glm::vec3(2, -4, 3), glm::vec3(0.1, 0.2, -0.3), glm::vec4(0, 0, 0, 1));
    glm::vec3 scale, translation, shear;
    glm::vec4 perspective;
    glm::quat orientation;
    assert(glm::decompose(matrix, scale, orientation, translation, shear, perspective));
    const auto actual = glm::recompose(scale, orientation, translation, shear, perspective);
    for (int c = 0; c != 4; ++c)
        for (int r = 0; r != 4; ++r)
            assert(std::abs(actual[c][r] - matrix[c][r]) < 1e-5f);
    std::puts("GLM_BASELINE mirrored affine recompose");
}
