// nbrgraph: per-frame neighbourhood statistics for batches of feature vectors.
//
//   nbrgraph [options] <frames.nbg>          read frames from a file
//   nbrgraph [options] --synth KIND:F:N:D:S  generate F frames of N points
//                                            (KIND = uniform | blobs | grid)
// options:
//   --radius R      (default 0.3)     --max-nbrs M (default 16)
//   --k K           (default 8)       --leaf L     (default 10)
//   --dump FILE     write one line per point: in_radius near_sum knn_mean
//   --write FILE    save the (synthetic) frames to FILE and exit
//   --stats         print timing and allocation counters to stderr
//
// File format (little endian): "NBG1", u32 dim, then repeated frames:
// u32 n followed by n*dim float32 values.
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "alloc_counter.hpp"
#include "nbr_graph.hpp"

namespace
{
struct Frames
{
    size_t                          dim = 0;
    std::vector<std::vector<float>> frames;
};

uint64_t splitmix(uint64_t& s)
{
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z          = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z          = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
double unit(uint64_t& s) { return static_cast<double>(splitmix(s) >> 11) * (1.0 / 9007199254740992.0); }

Frames synth(const std::string& spec)
{
    char     kind[32] = {0};
    unsigned nf = 0, n = 0, d = 0;
    unsigned long long seed = 0;
    if (std::sscanf(spec.c_str(), "%31[^:]:%u:%u:%u:%llu", kind, &nf, &n, &d, &seed) != 5 || !d)
        throw std::runtime_error("bad --synth spec: " + spec);
    Frames   fr;
    uint64_t s = seed * 0x2545F4914F6CDD1Dull + 1;
    fr.dim     = d;
    for (unsigned f = 0; f < nf; ++f)
    {
        std::vector<float> v(static_cast<size_t>(n) * d);
        if (!std::strcmp(kind, "uniform"))
        {
            for (auto& x : v) x = static_cast<float>(unit(s));
        }
        else if (!std::strcmp(kind, "blobs"))
        {
            const unsigned      nc = 24;
            std::vector<double> c(static_cast<size_t>(nc) * d);
            for (auto& x : c) x = unit(s) * 4.0;
            for (unsigned i = 0; i < n; ++i)
            {
                const unsigned k = static_cast<unsigned>(splitmix(s) % nc);
                for (unsigned j = 0; j < d; ++j)
                {
                    // sum of 4 uniforms ~ bell shaped
                    const double g = unit(s) + unit(s) + unit(s) + unit(s) - 2.0;
                    v[static_cast<size_t>(i) * d + j] = static_cast<float>(c[k * d + j] + 0.35 * g);
                }
            }
        }
        else if (!std::strcmp(kind, "grid"))
        {
            for (unsigned i = 0; i < n; ++i)
                for (unsigned j = 0; j < d; ++j)
                    v[static_cast<size_t>(i) * d + j] = static_cast<float>(splitmix(s) % 9);
        }
        else
            throw std::runtime_error(std::string("unknown synth kind: ") + kind);
        fr.frames.push_back(std::move(v));
    }
    return fr;
}

Frames readFile(const char* path)
{
    FILE* fp = std::fopen(path, "rb");
    if (!fp) throw std::runtime_error(std::string("cannot open ") + path);
    char     magic[4];
    uint32_t dim = 0;
    if (std::fread(magic, 1, 4, fp) != 4 || std::memcmp(magic, "NBG1", 4) ||
        std::fread(&dim, 4, 1, fp) != 1 || !dim)
    {
        std::fclose(fp);
        throw std::runtime_error("bad header");
    }
    Frames   fr;
    uint32_t n;
    fr.dim = dim;
    while (std::fread(&n, 4, 1, fp) == 1)
    {
        std::vector<float> v(static_cast<size_t>(n) * dim);
        if (std::fread(v.data(), sizeof(float), v.size(), fp) != v.size())
        {
            std::fclose(fp);
            throw std::runtime_error("truncated frame");
        }
        fr.frames.push_back(std::move(v));
    }
    std::fclose(fp);
    return fr;
}

void writeFile(const char* path, const Frames& fr)
{
    FILE* fp = std::fopen(path, "wb");
    if (!fp) throw std::runtime_error(std::string("cannot create ") + path);
    const uint32_t dim = static_cast<uint32_t>(fr.dim);
    std::fwrite("NBG1", 1, 4, fp);
    std::fwrite(&dim, 4, 1, fp);
    for (const auto& v : fr.frames)
    {
        const uint32_t n = static_cast<uint32_t>(v.size() / fr.dim);
        std::fwrite(&n, 4, 1, fp);
        std::fwrite(v.data(), sizeof(float), v.size(), fp);
    }
    std::fclose(fp);
}

uint64_t fnv(uint64_t h, const void* p, size_t len)
{
    const auto* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < len; ++i) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

}  // namespace

int main(int argc, char** argv)
{
    nbrgraph::Params p;
    std::string      in, synthSpec, dumpPath, writePath;
    bool             stats = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a    = argv[i];
        auto              next = [&]() -> const char*
        {
            if (i + 1 >= argc)
            {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--radius") p.radius = std::strtof(next(), nullptr);
        else if (a == "--max-nbrs") p.max_nbrs = static_cast<uint32_t>(std::strtoul(next(), nullptr, 10));
        else if (a == "--k") p.k = static_cast<uint32_t>(std::strtoul(next(), nullptr, 10));
        else if (a == "--leaf") p.leaf_size = std::strtoul(next(), nullptr, 10);
        else if (a == "--synth") synthSpec = next();
        else if (a == "--dump") dumpPath = next();
        else if (a == "--write") writePath = next();
        else if (a == "--stats") stats = true;
        else if (!a.empty() && a[0] == '-')
        {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
        else in = a;
    }
    if (in.empty() == synthSpec.empty())
    {
        std::fprintf(stderr, "usage: nbrgraph [options] (<frames.nbg> | --synth KIND:F:N:D:SEED)\n");
        return 2;
    }

    try
    {
        const Frames fr = synthSpec.empty() ? readFile(in.c_str()) : synth(synthSpec);
        if (!writePath.empty())
        {
            writeFile(writePath.c_str(), fr);
            return 0;
        }

        FILE* dump = nullptr;
        if (!dumpPath.empty())
        {
            dump = std::fopen(dumpPath.c_str(), "w");
            if (!dump) throw std::runtime_error("cannot create " + dumpPath);
        }

        nbrgraph::GraphBuilder              gb(p);
        std::vector<nbrgraph::PointStats>   out;
        size_t                              points = 0;
        uint64_t                            total_in = 0;
        double                              process_s = 0;
        const unsigned long long            a0 = alloc_counter::count();
        for (size_t f = 0; f < fr.frames.size(); ++f)
        {
            nbrgraph::FrameView v{fr.frames[f].data(), fr.frames[f].size() / fr.dim, fr.dim};
            const auto          t0 = std::chrono::steady_clock::now();
            gb.process(v, out);
            process_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

            uint64_t h   = 0xCBF29CE484222325ull;
            uint64_t sin = 0;
            double   sn = 0, sk = 0;
            for (const auto& s : out)
            {
                sin += s.in_radius;
                sn += s.near_sum;
                sk += s.knn_mean;
                h = fnv(h, &s.in_radius, sizeof(s.in_radius));
                if (dump)
                    std::fprintf(dump, "%u %.9g %.9g\n", s.in_radius, s.near_sum, s.knn_mean);
            }
            points += out.size();
            total_in += sin;
            std::printf(
                "frame %zu n=%zu in_radius=%" PRIu64 " near_sum=%.6f knn_mean=%.6f count_digest=%016" PRIx64 "\n",
                f, out.size(), sin, sn, sk, h);
        }
        const unsigned long long a1 = alloc_counter::count();
        if (dump) std::fclose(dump);
        std::printf("frames=%zu points=%zu in_radius_total=%" PRIu64 "\n", fr.frames.size(), points, total_in);
        if (stats)
        {
            std::fprintf(stderr, "process time   %.3f s\n", process_s);
            std::fprintf(stderr, "points/s       %.0f\n", points / (process_s > 0 ? process_s : 1));
            std::fprintf(stderr, "allocations    %llu (%.3f per point)\n", a1 - a0,
                         points ? static_cast<double>(a1 - a0) / points : 0.0);
        }
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "nbrgraph: %s\n", e.what());
        return 1;
    }
    return 0;
}
