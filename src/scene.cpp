#include "scene.h"
#include "objects.h"

#include <stdexcept>

Scene::Scene()
    : m_markovEnabled(false),
      m_markov(),
      m_markovStats(),
      m_markovRecorder(0),
      m_markovRaySeq(0) {
}

void Scene::add(Object *object) {
    m_objects.push_back( object );
}

ObjectIntersection Scene::intersect(const Ray &ray) {
    ObjectIntersection isct = ObjectIntersection();
    ObjectIntersection temp;
    long size = m_objects.size();

    for (int i=0; i<size; i++){
        temp = m_objects.at((unsigned)i)->get_intersection(ray);

        if (temp.hit) {
            if (isct.u == 0 || temp.u < isct.u) isct = temp;
        }
    }
    return isct;
}

Vec Scene::trace_ray(const Ray &ray, int depth, unsigned short*Xi) {
    if (m_markovEnabled) {
        // No volume interaction and no explicit lights: the Markov machinery
        // is observationally the original tracer, so delegate to preserve the
        // exact colours and erand48 successor stream.
        if (m_markov.medium && m_markov.medium->bothSigmaZero() &&
            m_markov.lights.empty()) {
            return trace_legacy(ray, depth, Xi);
        }
        ++m_markovRaySeq;
        return markov_trace_ray(*this, m_markov, m_markovStats, ray, Xi,
                                 m_markovRecorder, m_markovRaySeq);
    }
    return trace_legacy(ray, depth, Xi);
}

Vec Scene::trace_legacy(const Ray &ray, int depth, unsigned short*Xi) {

    ObjectIntersection isct = intersect(ray);

    // If no hit, return world colour
    if (!isct.hit) return Vec();

    if (isct.m.get_type() == EMIT) return isct.m.get_emission();

    Vec colour = isct.m.get_colour();

    // Calculate max reflection
    double p = colour.x>colour.y && colour.x>colour.z ? colour.x : colour.y>colour.z ? colour.y : colour.z;

    // Russian roulette termination.
    // If random number between 0 and 1 is > p, terminate and return hit object's emmission
    double rnd = erand48(Xi);
    if (++depth>5){
        if (rnd<p*0.9) { // Multiply by 0.9 to avoid infinite loop with colours of 1.0
            colour=colour*(0.9/p);
        }
        else {
            return isct.m.get_emission();
        }
    }

    Vec x = ray.origin + ray.direction * isct.u;
    Ray reflected = isct.m.get_reflected_ray(ray, x, isct.n, Xi);

    return colour.mult( trace_legacy(reflected, depth, Xi) );
}

void Scene::set_markov_medium(const MarkovBox& box,
                              std::shared_ptr<const MarkovMedium> medium,
                              const std::vector<MarkovPointLight>& lights,
                              unsigned maxEvents) {
    // Validate the complete candidate configuration first; only touch the
    // active state once every field is accepted so a failure keeps the old
    // configuration (and its statistics) intact.
    markov_validate_config(box, medium, lights, maxEvents);

    MarkovConfig next;
    next.box = box;
    next.medium = medium;
    next.lights = lights;
    next.maxEvents = maxEvents;

    m_markov = next;
    m_markovEnabled = true;
    m_markovStats = MarkovStats();
}

void Scene::clear_markov_medium() {
    m_markovEnabled = false;
    m_markov = MarkovConfig();
    m_markovStats = MarkovStats();
}

void Scene::reset_markov_stats() {
    m_markovStats = MarkovStats();
}

const MarkovStats& Scene::markov_stats() const {
    return m_markovStats;
}

bool Scene::markov_enabled() const {
    return m_markovEnabled;
}

void Scene::set_markov_recorder(MarkovRecorder *recorder) {
    m_markovRecorder = recorder;
}
