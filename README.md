Build with the system C compiler, ar and libm:

    bash task_support/run.sh baseline

The baseline generates and decodes a stereo signal without audio hardware.
The source contains libvorbis and the small libogg dependency. Their licenses are COPYING and vendor/ogg/COPYING.
The target mode expects test/strict_packet_test.c and examples/strict_packet.c; it runs the registered Header, Payload and Transaction cases, the example and the baseline.
