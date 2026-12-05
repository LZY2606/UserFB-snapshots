/*
mp4ff-mvhevc inspects and creates MV-HEVC (Multi-View HEVC) MP4 files, such as stereo and Apple spatial video.

The info subcommand prints, for each video track, the base layer configuration (hvcC with its VPS),
the enhancement layer configuration (lhvC), Dolby Vision configuration, the Apple spatial video
metadata (vexu with stri, hero, blin and proj, and hfov), the number of samples and the frame rate.
It also prints the sample groups and track groups. With -idr, it lists the sync (IDR) frames.

The add subcommand muxes an HEVC bitstream, either as Annex B or in an mp4 file, into a progressive
mp4 file with hvcC for the base layer and, if the bitstream has parameter sets for a second layer,
lhvC for that layer. An Annex B input needs the frame rate as -fps. With -spatial, it adds the
Apple spatial video metadata vexu and hfov.

With -ols N, add projects the stream onto source VPS output layer set number N: only the NAL units
of the OLS output layers and their direct/indirect dependency closure are kept in the samples and
configuration, the VPS bytes are carried unchanged (so the source OLS numbering is preserved), and
the generated oinf/linf sample groups describe exactly that OLS and its retained layers. The output
oinf keeps N as OutputLayerSetIdx and marks only the displayed layers as output; lhvC is omitted when
no enhancement layer remains. A single output view suppresses vexu/stri/hero spatial markers. Without
-ols, all layers are muxed exactly as before. The supported scope is one video track, one stable
hvcC/lhvC configuration, fixed sample duration, at most eight layers and eight layer sets/OLSs.

	Usage:

		mp4ff-mvhevc info [-idr] <input.mp4>                       Display MV-HEVC metadata
		mp4ff-mvhevc add [options] <input.hevc|mp4> <output.mp4>   Mux into an MV-HEVC MP4
		mp4ff-mvhevc -version                                      Print version and exit

	info options:

		-idr
			show IDR (sync) frame positions

	add options:

		-baseline uint
			camera baseline in micrometers (default 63500)
		-fps float
			frame rate, required for .hevc input (e.g. 23.976, 24, 30, 60)
		-hero string
			hero eye: left, right, or none (default "left")
		-hfov uint
			horizontal field of view in 1/1000 degrees (default 63500)
		-ols uint
			select a source VPS output layer set (OLS) number and project onto its
			necessary layer closure; omitted means all layers
		-reversed
			eye views are reversed (right eye is base layer)
		-spatial
			add Apple spatial video metadata (vexu/hfov)
*/
package main
