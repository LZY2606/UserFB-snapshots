cmake_minimum_required(VERSION 3.16)
project(xvid_task C)
set(CMAKE_C_STANDARD 99)
find_package(Threads REQUIRED)
set(SOURCES
  ../xvidcore/src/decoder.c
  ../xvidcore/src/encoder.c
  ../xvidcore/src/xvid.c
  ../xvidcore/src/bitstream/bitstream.c
  ../xvidcore/src/bitstream/cbp.c
  ../xvidcore/src/bitstream/mbcoding.c
  ../xvidcore/src/dct/fdct.c
  ../xvidcore/src/dct/idct.c
  ../xvidcore/src/dct/simple_idct.c
  ../xvidcore/src/image/colorspace.c
  ../xvidcore/src/image/image.c
  ../xvidcore/src/image/interpolate8x8.c
  ../xvidcore/src/image/font.c
  ../xvidcore/src/image/postprocessing.c
  ../xvidcore/src/image/qpel.c
  ../xvidcore/src/image/reduced.c
  ../xvidcore/src/motion/estimation_bvop.c
  ../xvidcore/src/motion/estimation_common.c
  ../xvidcore/src/motion/estimation_gmc.c
  ../xvidcore/src/motion/estimation_pvop.c
  ../xvidcore/src/motion/estimation_rd_based.c
  ../xvidcore/src/motion/estimation_rd_based_bvop.c
  ../xvidcore/src/motion/gmc.c
  ../xvidcore/src/motion/motion_comp.c
  ../xvidcore/src/motion/vop_type_decision.c
  ../xvidcore/src/motion/sad.c
  ../xvidcore/src/motion/temporal_aq.c
  ../xvidcore/src/prediction/mbprediction.c
  ../xvidcore/src/plugins/plugin_single.c
  ../xvidcore/src/plugins/plugin_2pass1.c
  ../xvidcore/src/plugins/plugin_2pass2.c
  ../xvidcore/src/plugins/plugin_lumimasking.c
  ../xvidcore/src/plugins/plugin_dump.c
  ../xvidcore/src/plugins/plugin_psnr.c
  ../xvidcore/src/plugins/plugin_ssim.c
  ../xvidcore/src/plugins/plugin_psnrhvsm.c
  ../xvidcore/src/quant/quant_h263.c
  ../xvidcore/src/quant/quant_matrix.c
  ../xvidcore/src/quant/quant_mpeg.c
  ../xvidcore/src/utils/emms.c
  ../xvidcore/src/utils/mbtransquant.c
  ../xvidcore/src/utils/mem_align.c
  ../xvidcore/src/utils/mem_transfer.c
  ../xvidcore/src/utils/timer.c
)
add_library(xvidcore STATIC ${SOURCES})
# temporal_aq.c is part of the library; the feature stays dormant unless the
# caller sets XVID_GLOBAL_TEMPORAL_AQ in xvid_enc_create_t.global.
target_compile_definitions(xvidcore PRIVATE ARCH_IS_GENERIC ARCH_IS_64BIT HAVE_PTHREAD)
target_include_directories(xvidcore PUBLIC ../xvidcore/src)
target_link_libraries(xvidcore PUBLIC Threads::Threads m)
