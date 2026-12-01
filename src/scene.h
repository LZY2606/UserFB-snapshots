#ifndef SCENE_H
#define SCENE_H

#include "ray.h"
#include "vector.h"
#include "objects.h"
#include "markov_transport.h"

class Scene {
private:
    std::vector<Object*> m_objects;

    bool m_markovEnabled;
    MarkovConfig m_markov;
    MarkovStats m_markovStats;
    MarkovRecorder *m_markovRecorder;
    unsigned long m_markovRaySeq;

    // Original recursive path tracer (DIFF/SPEC/EMIT + Russian roulette).
    // Kept verbatim for the disabled mode and for the inert-medium
    // (both sigma zero, no point lights) equivalence path.
    Vec trace_legacy(const Ray &ray, int depth, unsigned short*Xi);

public:
    Scene();
    void add(Object *object);
    ObjectIntersection intersect(const Ray &ray);
    Vec trace_ray(const Ray &ray, int depth, unsigned short*Xi);

    // Enable the two-phase Markov fog inside `box` with the given point
    // lights and event budget.  The whole configuration is validated before
    // the active one is replaced; a failure leaves the old configuration in
    // place and throws std::invalid_argument.
    void set_markov_medium(const MarkovBox& box,
                           std::shared_ptr<const MarkovMedium> medium,
                           const std::vector<MarkovPointLight>& lights,
                           unsigned maxEvents);
    void clear_markov_medium();
    void reset_markov_stats();
    const MarkovStats& markov_stats() const;
    bool markov_enabled() const;

    // Optional event sink used by the example CSV output (non-owning).
    void set_markov_recorder(MarkovRecorder *recorder);
};

#endif //SCENE_H
