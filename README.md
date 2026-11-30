audaspace
=========

Audaspace (pronounced "outer space") is a high level audio library written in C++ with language bindings for Python for example. It started out as the audio engine of the 3D modelling application Blender and is now released as a standalone library.

Documentation and Community
---------------------------

The documentation including guides for building and installing, demos, tutorials as well as the API reference for C++, C and python can be found on https://audaspace.github.io.

Bug reports and feature requests should go to the [issue tracker](https://github.com/audaspace/audaspace/issues).

For any other discussions about audaspace there is a [mailing list](https://groups.google.com/forum/#!forum/audaspace) and there is also the IRC channel #audaspace on irc.freenode.net.

Features
--------

The following (probably incomplete) features are supported by audaspace:

* input/output devices
 * input from microphones, line in, etc.
 * output devices including 3D audio support
* file reading/writing
* filters like low-/highpass and effects like delay, reverse or fading
* generators for simple waveforms like silence, sine and triangle
* respecification - this term is used for changing stream parameters which are
 * channel count - channel remapping
 * sample format - the library internally uses 32 bit floats
 * sample rate - resampling
* simple (superposition, joining and ping-pong aka forward-reverse) and more complex (non-linear audio editing) sequencing of sounds

Sequence bus graph
------------------

A `Sequence` can mix its entries through up to eight shared echo return buses
using a `BusGraph` (`include/sequence/BusGraph.h`). Each entry sends its
post-volume, post-pan signal to one or more buses via `SequenceEntry::setBusSends()`;
the default is a single send with gain 1 to bus 0. Edges carry a gain and a
delay in output audio frames (0..4096). Zero delay edges are evaluated in
topological order within one sample, positive delay edges post their value to
the target bus at frame `n + delay`. Every bus is summed with its `output`
gain before the sequence volume is applied; there is no limiting or
normalisation.

Delivery timing is fixed when a contribution is posted: its value, target bus
and arrival frame never change, even if the graph is edited later. A graph
change only affects input and postings from that point on. Readers adopt the
latest complete configuration at the start of their next `read()` without
moving their output cursor. Shrinking the bus count cancels pending
contributions targeting the removed buses immediately; widening it again does
not revive them. Edits are validated when made and throw
`std::invalid_argument` without changing the previous graph or send table.

`IReader::seek()` drops all in-flight contributions and replays the scene from
the beginning up to the target frame with the current configuration, chunked
through a fixed work block. The replay is O(p) in the seek position and never
stores the whole PCM.

See `examples/bus_graph_example.cpp` for a headless example that writes a
stereo 32 bit float PCM file with tails from before and after a graph change.

License
-------

> Copyright © 2009-2026 Jörg Müller. All rights reserved.
>
> Licensed under the Apache License, Version 2.0 (the "License");
> you may not use this file except in compliance with the License.
> You may obtain a copy of the License at
>
>   http://www.apache.org/licenses/LICENSE-2.0
>
> Unless required by applicable law or agreed to in writing, software
> distributed under the License is distributed on an "AS IS" BASIS,
> WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
> See the License for the specific language governing permissions and
> limitations under the License.
