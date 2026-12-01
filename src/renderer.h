#ifndef RENDERER_H
#define RENDERER_H

#include "vector.h"
#include "scene.h"
#include "camera.h"

class Renderer {

private:
    Scene *m_scene;
    Camera *m_camera;
    Vec *m_pixel_buffer;

public:
    Renderer(Scene *scene, Camera *camera);
    ~Renderer();
    void render(int samples=4);
    void save_image(const char * file_path);

    // Linear (un-tonemapped) pixel observation used by the markov example CSV.
    Vec get_pixel(int x, int y) const;
    int width() const;
    int height() const;
};

#endif //RENDERER_H
