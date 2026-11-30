#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "overlapping_wfc.hpp"
#include "wfc.hpp"

/**
 * Generate a periodic vein-like texture with the topology-constrained
 * entry of OverlappingWFC and save it as a binary PPM plus a stats file.
 *
 * Usage: texture_topology <output_dir>
 * Writes <output_dir>/texture.ppm and <output_dir>/stats.txt.
 */
int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <output_dir>\n", argv[0]);
    return 1;
  }
  const std::string dir = argv[1];

  // Programmatically generated sample: an 8x8 torus holding a horizontal
  // two-row band of color 1 on color 0. Patterns of size N=2 are extracted
  // from it by the overlapping model.
  const unsigned sample_size = 8;
  Array2D<uint8_t> sample(sample_size, sample_size, 0);
  for (unsigned x = 0; x < sample_size; x++) {
    sample.get(2, x) = 1;
    sample.get(3, x) = 1;
  }

  const unsigned out_width = 16;  // x axis (the one the veins wind around)
  const unsigned out_height = 12; // y axis (no winding allowed around it)
  OverlappingWFCOptions options{/*periodic_input=*/true,
                                /*periodic_output=*/true,
                                /*out_height=*/out_height,
                                /*out_width=*/out_width,
                                /*symmetry=*/1,
                                /*ground=*/false,
                                /*pattern_size=*/2};
  OverlappingWFC<uint8_t> model(sample, options, 17);

  TopologyOptions topology_options;
  topology_options.nodeLimit = 1000000;
  // One pixel (x=4, y=6) is required to be foreground.
  const std::vector<std::array<unsigned, 2>> required = {{{4, 6}}};

  TopologyImageResult<uint8_t> result =
      model.run_topology(uint8_t(1), required, topology_options, 7);
  if (result.status != TopologyStatus::success || !result.image.has_value()) {
    std::fprintf(stderr, "topology synthesis failed: status=%d\n",
                 static_cast<int>(result.status));
    return 1;
  }

  const unsigned width = result.image->width;
  const unsigned height = result.image->height;
  // The mask must agree with the image foreground color pixel by pixel.
  for (unsigned i = 0; i < width * height; i++) {
    uint8_t foreground = result.image->data[i] == 1 ? 1 : 0;
    if (foreground != result.mask[i]) {
      std::fprintf(stderr, "mask/image mismatch at pixel %u\n", i);
      return 1;
    }
  }

  // Save the texture: color 1 maps to 255, every other color maps to 0.
  {
    std::ofstream out(dir + "/texture.ppm", std::ios::binary);
    if (!out) {
      return 1;
    }
    out << "P6\n" << width << " " << height << "\n255\n";
    for (unsigned i = 0; i < width * height; i++) {
      unsigned char v = result.image->data[i] == 1 ? 255 : 0;
      out.put(static_cast<char>(v));
      out.put(static_cast<char>(v));
      out.put(static_cast<char>(v));
    }
    if (!out) {
      return 1;
    }
  }

  // Save the search statistics.
  {
    std::ofstream out(dir + "/stats.txt");
    if (!out) {
      return 1;
    }
    const TopologyStats &s = result.stats;
    out << "texture_topology example\n"
        << "sample: 8x8 torus with a horizontal two-row band of color 1 on "
           "color 0; N=2 patterns extracted by the overlapping model\n"
        << "output: width(x)=" << width << " height(y)=" << height
        << ", periodic on both axes\n"
        << "axes: x is the horizontal axis; the foreground veins must form a "
           "single connected band winding exactly once around x.\n"
        << "      y is the vertical axis; no winding around y is allowed.\n"
        << "required pixel: {x=4, y=6} forced to foreground (color 1)\n"
        << "status: success\n"
        << "decisions: " << s.decisions
        << "  # candidate branches actually tried\n"
        << "backtracks: " << s.backtracks
        << "  # tried branches abandoned\n"
        << "topologyPasses: " << s.topologyPasses
        << "  # graph inference rounds run to a fixed point\n"
        << "projectedPixels: " << s.projectedPixels
        << "  # physical pixel domain visits\n"
        << "forcedArticulations: " << s.forcedArticulations
        << "  # optional pixels forced foreground as cut vertices\n"
        << "windingBans: " << s.windingBans
        << "  # optional pixels banned for closing a forbidden winding\n"
        << "peakTrailEntries: " << s.peakTrailEntries
        << "  # peak undoable change records held during search\n";
    if (!out) {
      return 1;
    }
  }

  return 0;
}
