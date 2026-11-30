#ifndef SCENE_H
#define SCENE_H

#include <memory>
#include <vector>

#include "ray.h"
#include "vector.h"
#include "objects.h"
#include "markov_transport.h"

class Scene {
private:
    std::vector<Object*> m_objects;

    // Markov two-phase medium state (inactive unless m_markov_enabled).
    bool m_markov_enabled;
    MarkovBox m_markov_box;
    std::shared_ptr<const MarkovMedium> m_markov_medium;
    std::vector<MarkovPointLight> m_markov_lights;
    unsigned m_markov_max_events;
    MarkovStats m_markov_stats;

    // Iterative Markov-mode transport, defined in markov_transport.cpp.
    Vec trace_ray_markov(const Ray &ray, unsigned short *Xi);

public:
    Scene();
    void add(Object *object);
    ObjectIntersection intersect(const Ray &ray);
    Vec trace_ray(const Ray &ray, int depth, unsigned short*Xi);

    // Enables the Markov medium mode.  The whole configuration is validated
    // before anything is replaced; on invalid input std::invalid_argument is
    // thrown and the previous configuration is kept.
    void set_markov_medium(const MarkovBox &box,
                           std::shared_ptr<const MarkovMedium> medium,
                           const std::vector<MarkovPointLight> &lights,
                           unsigned maxEvents);
    void clear_markov_medium();
    void reset_markov_stats();
    const MarkovStats &markov_stats() const;
};

#endif //SCENE_H
