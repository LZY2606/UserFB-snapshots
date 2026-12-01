# Spatial audio encoding / decoding and binauralization library

**libspatialaudio** is an open-source, real-time and cross-platform C++ library for spatial audio encoding, decoding and rendering.
It provides a unified framework for working with different spatial audio formats and playback environments, from multichannel loudspeakers to headphones.

At its core is the `Renderer` class, which brings together multiple spatial audio techniques under one umbrella. Whether you are working with Ambisonics (HOA), audio objects, direct speaker feeds (e.g. 5.1/7.1), or binaural rendering, the `Renderer` provides a consistent interface for rendering multiple different streams.

Originally forked from **ambisonic-lib** by Aristotel Digenis it was expanded to support Higher Order Ambisonics *HOA* (**ACN/SN3D**) Ambisonics audio streams following the **Google spatial audio** specification:
<https://github.com/google/spatial-media/blob/master/docs/spatial-audio-rfc.md> and the **IETF codec Ambisonics** specification <https://tools.ietf.org/html/draft-ietf-codec-ambisonics>

It has since been expanded to include Object and speaker rendering, making it a more general purpose spatial audio library. These additions allow it to be used to render ITU Audio Definition Model **ADM** feeds (based on Rec. ITU-R BS.2127-1) and Alliance for Open Media's Immersive Audio and Formats **IAMF**.

## What You Can Do with libspatialaudio

**libspatialaudio** contains classes for implementing different spatial audio techniques and processing:

- **Ambisonics**: Encode, rotate, zoom, and decode HOA (up to 3rd order). Includes psychoacoustic optimizations for improved spatial perception. For more details on the Ambisonics capabilities of **libspatialaudio** please go [here](docs/AmbisonicsOverview.md).
- **Object-based Audio**: Encode and position individual sound sources in 3D space, rendered to speakers or headphones. Read more on how to spatialise object signals [here](docs/ObjectPanning.md).
- **Speaker Rendering**: Decode and route speaker streams or layouts to chosen output loudspeaker layouts. For a guide on how to render speaker signals see [here](docs/RendererOverview.md).
- **Binaural Rendering**: Render immersive audio for headphones using HRTFs (either custom SOFA files or the included MIT HRTF). Works with Ambisonics, object-based audio, or multichannel speaker layouts (5.1, 7.1, etc.). Read more on how to binauralise loudspeaker signals [here](docs/LoudspeakerBinauralization.md).

## Applications

While **libspatialaudio** is designed around core processing types rather than specific standards, it can be applied in workflows that use formats such as:

- **ADM (Audio Definition Model)**: for metadata-driven rendering of objects, speakers and HOA.
- **IAMF (Immersive Audio Model and Format)**: for next-generation immersive audio delivery.

Both of these application use the `Renderer` class to interpret metadata and route signals appropriately, whether for loudspeaker layouts or binaural output.

## Features

- Unified `Renderer` class for HOA, Object, Speaker, and Binaural processing.
- Ambisonics encoding, processing and decoding up to 3rd order (ACN/SN3D).
- Loudspeaker rendering to ITU and custom layouts.
- Binauralization with SOFA-based or built-in HRTFs.
- Object-based rendering with dynamic positioning.
- Suitable for both real-time and offline rendering workflows.
- Cross-platform C++ implementation.

## Learning About libspatialaudio

The documentation includes:

- background theory (mathematical, psychoacoustic, DSP)
  - All background theory sections have been written such that it should be accessible to anyone with some mathematical background.
However, even without a mathematical background you should still be able to follow what is going on.
- implementation details (lays out the choices made while writing the library).
- code examples (overviews of the main classes and code examples).

To learn more about the Ambisonics processors start [here](docs/AmbisonicsOverview.md).

To learn more about the main `Renderer` start [here](docs/AdmRendererOverview.md).

These two documents provide full examples of both signal flows, as well as links to more details for those who want to learn more or get more specific details.

For those who do not need to know the background theory, most documentation pages contain a link at the top to take you directly to details of the code, as well as an example of how to implement it.

## Building libspatialaudio

Clone the repository (if you haven't already):

```bash
git clone https://github.com/videolabs/libspatialaudio.git
cd libspatialaudio
```

To build **libspatialaudio**, either Meson or CMake can be used:

### Meson

1. Create a `build` directory and configure the project:

   ```bash
   meson setup build
   ```

2. Build the project:

   ```bash
   meson compile -C build
   ```

### CMake

1. Create a `build` directory and configure the project:

   ```bash
   cmake -B build
   ```

2. Build the project:

   ```bash
   cmake --build build
   ```

## Offline input-time HRTF switching

`AmbisonicBinauralizer` offers a second operating mode for offline headphone
mixing in which a B-format track swaps between several already projected
HRTF filter banks while playing. Each input sample keeps the response that was
bound to it when it entered the renderer: a sound emitted before a switch
keeps ringing out with the old bank (including its full echo tail), while only
samples emitted after the switch enter the new response. An optional linear
fade blends the two banks on the input samples of the transition region.

This mode is a uniformly partitioned (fixed `2B`-point FFT) overlap-add
convolution and introduces a constant latency of `B` frames: output frame
`n + B` equals the rendered frame `n`, so the first `B` output frames are
silence. The coefficients you supply are the final convolution coefficients,
so no normalization, symmetric-head assumption or shelf filtering is applied
and the two ears may use completely different kernels.

```cpp
#include "AmbisonicBinauralizer.h"
#include "BFormat.h"
#include <cmath>
#include <cstdint>
#include <vector>

using namespace spaudio;

int main()
{
    const unsigned order = 1;                 // first order, 3D ACN/SN3D
    const unsigned C = (order + 1) * (order + 1); // 4 channels
    const unsigned B = 64;                    // partition size, latency = B
    const unsigned K = 128;                   // max kernel length
    const unsigned N = 8 * B;                 // synthetic track length

    // Two banks of final binaural coefficients: 2*C vectors, the left ear's
    // C channels followed by the right ear's C channels. Empty vectors are
    // silent kernels; shorter vectors are zero padded to K.
    FilterBank bank0(2 * C), bank1(2 * C);
    for (std::size_t i = 0; i < bank0.size(); ++i)
    {
        bank0[i].assign(K, 0.f);
        bank1[i].assign(K, 0.f);
        bank0[i][0] = (i == 0) ? 1.f : 0.1f;  // bank 0: mostly direct sound
        bank1[i][0] = (i == 0) ? 1.f : 0.1f;  // bank 1: a different response
        bank1[i][K - 1] = 0.25f;              // with a long late echo
    }

    AmbisonicBinauralizer renderer;
    if (!renderer.ConfigureInputTime(order, B, K, bank0))
        return 1;                             // bank0 is the initial bank H0

    // Switch to bank1 at absolute input frame 3*B, fading over B samples.
    // Events are queued between Process() calls and must be spaced by >= 2B.
    if (!renderer.QueueInputTime(3ull * B, B, bank1))
        return 1;

    BFormat input;
    input.Configure(order, true, B);
    std::vector<float> left(B), right(B);
    float* out[2] = { left.data(), right.data() };
    std::vector<float> renderedL, renderedR;

    for (unsigned block = 0; block < N / B; ++block)
    {
        input.Reset();
        for (unsigned c = 0; c < C; ++c)
            for (unsigned n = 0; n < B; ++n)
                // Synthetic signal: a per-channel sine plus an impulse.
                input.GetChannelPointer(c)[n] =
                    0.1f * std::sin(0.05f * (block * B + n))
                    + (n == 0 && c == 0 ? 0.5f : 0.f);

        renderer.Process(&input, out, B);     // n in [0, B], in == out frames
        renderedL.insert(renderedL.end(), left.begin(), left.end());
        renderedR.insert(renderedR.end(), right.begin(), right.end());
    }

    // End the stream and flush the B-frame delay plus every filter tail.
    // Process + Drain together deliver exactly N + B + K - 1 frames.
    std::vector<float> tailL(1024), tailR(1024);
    float* tail[2] = { tailL.data(), tailR.data() };
    for (;;)
    {
        const std::size_t got = renderer.DrainInputTime(tail, tailL.size());
        if (got == 0)
            break;
        renderedL.insert(renderedL.end(), tailL.begin(), tailL.begin() + got);
        renderedR.insert(renderedR.end(), tailR.begin(), tailR.begin() + got);
    }
    return 0;
}
```

Because every input block is tagged with the bank it was actually bound to,
a single impulse emitted just before an `F = 0` switch still produces the old
bank's late echo after the switch point; the switch never re-filters history.
`Reset()` returns the renderer to the initial bank, input index zero and the
full `B`-frame delay, and the fixed-HRTF `Configure()` path described above is
left entirely unchanged.

## License

libspatialaudio is released under LGPLv2.1 (or later) and is also available
under a commercial license. For full details see [here](LICENSE).
