// objstat: load an OBJ with tinyobj::LoadObj and print what came out plus
// CPU time and peak resident memory of the process.
//
//   objstat <file.obj> [mtl_basedir] [--no-triangulate]
#define TINYOBJLOADER_IMPLEMENTATION
#include "tiny_obj_loader.h"

#include <sys/resource.h>

#include <cstdio>
#include <cstring>

static double cpu_seconds() {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 + ru.ru_stime.tv_sec +
         ru.ru_stime.tv_usec * 1e-6;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s file.obj [mtl_basedir] [--no-triangulate]\n", argv[0]);
    return 2;
  }
  const char *basedir = NULL;
  bool triangulate = true;
  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "--no-triangulate")) triangulate = false;
    else basedir = argv[i];
  }
  tinyobj::attrib_t attrib;
  std::vector<tinyobj::shape_t> shapes;
  std::vector<tinyobj::material_t> materials;
  std::string warn, err;
  double t0 = cpu_seconds();
  bool ok = tinyobj::LoadObj(&attrib, &shapes, &materials, &warn, &err, argv[1],
                             basedir, triangulate);
  double t1 = cpu_seconds();
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
#ifdef __APPLE__
  double peak_mib = ru.ru_maxrss / (1024.0 * 1024.0);
#else
  double peak_mib = ru.ru_maxrss / 1024.0;
#endif
  size_t faces = 0, indices = 0;
  for (size_t i = 0; i < shapes.size(); i++) {
    faces += shapes[i].mesh.num_face_vertices.size();
    indices += shapes[i].mesh.indices.size();
  }
  printf("ok=%d shapes=%zu faces=%zu indices=%zu vertices=%zu materials=%zu\n",
         ok ? 1 : 0, shapes.size(), faces, indices, attrib.vertices.size() / 3,
         materials.size());
  printf("warn_bytes=%zu err_bytes=%zu\n", warn.size(), err.size());
  printf("load_cpu_s=%.3f peak_rss_mib=%.1f\n", t1 - t0, peak_mib);
  return ok ? 0 : 1;
}
