/*
Copyright (c) 2015, Cisco Systems
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice, this
  list of conditions and the following disclaimer in the documentation and/or
  other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <memory.h>
#include <assert.h>

#include "global.h"
#include "getvlc.h"
#include "common_block.h"
#include "inter_prediction.h"
#include "intra_prediction.h"
#include "protect.h"

extern int zigzag16[16];
extern int zigzag64[64];
extern int zigzag256[256];

int YPOS, XPOS;

#undef TEMPLATE
#define TEMPLATE(func) (decoder_info->bitdepth == 8 ? func ## _lbd : func ## _hbd)

void read_sequence_header(decoder_info_t *decoder_info, stream_t *stream) {
  unsigned int width_field = get_flc(16, stream);
  if (width_field == 0) {
    /* A legal legacy stream can never have zero width, so a leading zero
     * word introduces the extension marker 00 00 54 4c 01. */
    unsigned int b3 = get_flc(8, stream);
    unsigned int b4 = get_flc(8, stream);
    unsigned int b5 = get_flc(8, stream);
    if (b3 != 0x54 || b4 != 0x4c || b5 != 0x01) {
      fprintf(stderr, "Unknown stream extension version.\n");
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      return;
    }
    decoder_info->protect_enabled = 1;
    width_field = get_flc(16, stream);
  }
  decoder_info->width = width_field;
  decoder_info->height = get_flc(16, stream);
  decoder_info->log2_sb_size = get_flc(3, stream);
  decoder_info->log2_sb_size = clip(decoder_info->log2_sb_size, log2i(MIN_BLOCK_SIZE), log2i(MAX_SB_SIZE));
  decoder_info->pb_split = get_flc(1, stream);
  decoder_info->tb_split_enable = get_flc(1, stream);
  decoder_info->max_num_ref = get_flc(2, stream) + 1;
  decoder_info->interp_ref = get_flc(2, stream);
  decoder_info->max_delta_qp = get_flc(1, stream);
  decoder_info->deblocking = get_flc(1, stream);
  decoder_info->clpf = get_flc(1, stream);
  decoder_info->use_block_contexts = get_flc(1, stream);
  decoder_info->bipred = get_flc(2, stream);
  decoder_info->qmtx = get_flc(1, stream);
  if (decoder_info->qmtx) {
    decoder_info->qmtx_offset = get_flc(6, stream) - 32;
  }
  decoder_info->subsample = get_flc(2, stream);
    decoder_info->subsample = // 0: 400  1: 420  2: 422  3: 444
    (decoder_info->subsample & 1) * 20 + (decoder_info->subsample & 2) * 22 +
    ((decoder_info->subsample & 3) == 3) * 2 + 400;
  decoder_info->num_reorder_pics = get_flc(4, stream);
  if (decoder_info->subsample != 400) {
    decoder_info->cfl_intra = get_flc(1, stream);
    decoder_info->cfl_inter = get_flc(1, stream);
  }
  decoder_info->bitdepth = get_flc(1, stream) ? 10 : 8;
  if (decoder_info->bitdepth == 10)
    decoder_info->bitdepth += 2 * get_flc(1, stream);
  decoder_info->input_bitdepth = get_flc(1, stream) ? 10 : 8;
  if (decoder_info->input_bitdepth == 10)
    decoder_info->input_bitdepth += 2 * get_flc(1, stream);
}

void read_frame_header(decoder_info_t *dec_info, stream_t *stream) {
  frame_info_t *frame_info = &dec_info->frame_info;
  frame_info->frame_type = get_flc(1, stream);
  frame_info->qp = get_flc(8, stream);
  frame_info->num_intra_modes = get_flc(4, stream);
  if (frame_info->frame_type != I_FRAME) {
    frame_info->num_ref = get_flc(2, stream) + 1;
    int r;
    for (r = 0; r < frame_info->num_ref; r++) {
      frame_info->ref_array[r] = get_flc(6, stream) - 1;
    }
    if (frame_info->num_ref == 2 && frame_info->ref_array[0] == -1) {
      frame_info->ref_array[frame_info->num_ref++] = get_flc(5, stream) - 1;
    }
  }
  else {
    frame_info->num_ref = 0;
  }
  frame_info->display_frame_num = get_flc(16, stream);

#if CDEF
  dec_info->cdef_damping[1] = dec_info->cdef_damping[0] = get_flc(2, stream) + 3;
  dec_info->cdef_bits = get_flc(2, stream);

  for (int i = 0; i < (1 << dec_info->cdef_bits); i++) {
    dec_info->cdef_presets[i].pri_strength[0] = get_flc(4, stream);
    dec_info->cdef_presets[i].skip_condition[0] = get_flc(1, stream);
    dec_info->cdef_presets[i].sec_strength[0] = get_flc(2, stream);
    if (dec_info->subsample != 400) {
      dec_info->cdef_presets[i].pri_strength[1] = get_flc(4, stream);
      dec_info->cdef_presets[i].skip_condition[1] = get_flc(1, stream);
      dec_info->cdef_presets[i].sec_strength[1] = get_flc(2, stream);
    }
  }
#endif
}


void read_mv(stream_t *stream,mv_t *mv,mv_t *mvp)
{
    mv_t mvd;
    int mvabs, mvsign = 0;

    /* MVX */
    if ((mvabs = get_vlc(7, stream)))
      mvsign = get_flc(1, stream);
    mvd.x = mvabs * (mvsign ? -1 : 1);
    mv->x = mvp->x + mvd.x;

    /* MVY */
    if ((mvabs = get_vlc(7, stream)))
      mvsign = get_flc(1, stream);
    mvd.y = mvabs * (mvsign ? -1 : 1);
    mv->y = mvp->y + mvd.y;
}



void read_coeff(stream_t *stream,int16_t *coeff,int size,int type){

  int16_t scoeff[MAX_QUANT_SIZE*MAX_QUANT_SIZE];
  int i,j,levelFlag,sign,level,pos,run,tmp,code;
  int qsize = min(size,MAX_QUANT_SIZE);
  int N = qsize*qsize;
  int level_mode;
  int chroma_flag = type&1;
  int intra_flag = (type>>1)&1;
  int vlc_adaptive = intra_flag && !chroma_flag;

  /* Initialize arrays */
  memset(scoeff,0,N*sizeof(int16_t));
  memset(coeff,0,size*size*sizeof(int16_t));

  pos = 0;
  /* Use one bit to signal chroma/last_pos=1/level=1 */
  if (chroma_flag==1){
    int tmp = get_flc(1, stream);
    if (tmp){
      sign = get_flc(1, stream);
      scoeff[pos] = sign ? -1 : 1;
      pos = N;
    }
  }

  /* Initiate forward scan */
  level_mode = 1;
  level = 1;
  while (pos < N){
    if (level_mode){
      /* Level-mode */
      while (pos < N && level > 0){
        level = get_vlc(vlc_adaptive,stream);
        if (level){
          sign = get_flc(1, stream);
        }
        else{
          sign = 1;
        }
        scoeff[pos] = sign ? -level : level;
        if (chroma_flag==0)
          vlc_adaptive = level > 3;
        pos++;
      }
    }
    if (pos >= N){
      break;
    }

    /* Run-mode */
    int eob;
    int eob_pos = chroma_flag ? 0 : 2;
    if (chroma_flag && size <= 8)
      code = get_vlc(10, stream);
    else
      code = get_vlc(6, stream);

    eob = code == eob_pos;
    if (eob) {
      break;
    }
    if (code > eob_pos) code -= 1;
    levelFlag = (code % 5) == 4;
    if (levelFlag)
      run = code / 5;
    else
      run = 4*(code/5) + code % 5;
    pos += run;

    /* Decode level and sign */
    if (levelFlag){
      tmp = get_vlc(0,stream);
      sign = tmp&1;
      level = (tmp>>1)+2;
    }
    else{
      level = 1;
      sign = get_flc(1, stream);
    }
    scoeff[pos] = sign ? -level : level;

    level_mode = level > 1; //Set level_mode
    pos++;
  } //while pos < N

  /* Perform inverse zigzag scan */
  int *zigzagptr = zigzag64;
  if (qsize==4)
    zigzagptr = zigzag16;
  else if (qsize==8)
    zigzagptr = zigzag64;
  else if (qsize==16)
    zigzagptr = zigzag256;
  for (i=0;i<qsize;i++){
    for (j=0;j<qsize;j++){
      coeff[i*qsize + j] = scoeff[zigzagptr[i*qsize + j]];
    }
  }
}

int read_delta_qp(stream_t *stream){
  int abs_delta_qp,sign_delta_qp,delta_qp;
  sign_delta_qp = 0;
  abs_delta_qp = get_vlc(0,stream);
  if (abs_delta_qp > 0)
    sign_delta_qp = get_flc(1, stream);
  delta_qp = sign_delta_qp ? -abs_delta_qp : abs_delta_qp;
  return delta_qp;
}
int read_block(decoder_info_t *decoder_info,stream_t *stream,block_info_dec_t *block_info, frame_type_t frame_type)
{
  int width = decoder_info->width;
  int height = decoder_info->height;
  int bit_start;
  int code,tb_split;
  int pb_part=0;
  cbp_t cbp;
  int stat_frame_type = decoder_info->bit_count.stat_frame_type; //TODO: Use only one variable for frame type

  int size = block_info->block_pos.size;
  int ypos = block_info->block_pos.ypos;
  int xpos = block_info->block_pos.xpos;

  YPOS = ypos;
  XPOS = xpos;

  int sizeY = size;
  int sizeC = size>>block_info->sub;

  mv_t mv,zerovec;
  mv_t mvp;
  mv_t mv_arr[4]; //TODO: Use mv_arr0 instead
  mv_t mv_arr0[4];
  mv_t mv_arr1[4];

  block_mode_t mode;
  intra_mode_t intra_mode = MODE_DC;

  int16_t *coeff_y = block_info->coeffq_y;
  int16_t *coeff_u = block_info->coeffq_u;
  int16_t *coeff_v = block_info->coeffq_v;

  zerovec.y = zerovec.x = 0;
  bit_start = stream->bitcnt;

  mode = decoder_info->mode;
  int coeff_block_type = (mode == MODE_INTRA)<<1;

  /* Initialize bit counter for statistical purposes */
  bit_start = stream->bitcnt;

  if (mode == MODE_SKIP){
    /* Derive skip vector candidates and number of skip vector candidates from neighbour blocks */
    mv_t mv_skip[MAX_NUM_SKIP];
    int num_skip_vec,skip_idx;
    inter_pred_t skip_candidates[MAX_NUM_SKIP];
    num_skip_vec = TEMPLATE(get_mv_skip)(ypos, xpos, width, height, size, size, 1 << decoder_info->log2_sb_size, decoder_info->deblock_data, skip_candidates);
    if (decoder_info->bit_count.stat_frame_type == B_FRAME && decoder_info->interp_ref == 2) {
      num_skip_vec = TEMPLATE(get_mv_skip_temp)(decoder_info->width, decoder_info->frame_info.phase, decoder_info->num_reorder_pics + 1, &block_info->block_pos, decoder_info->deblock_data, skip_candidates);
    }
    for (int idx = 0; idx < num_skip_vec; idx++) {
      mv_skip[idx] = skip_candidates[idx].mv0;
    }
    /* Decode skip index */
    if (num_skip_vec == 4)
      skip_idx = get_flc(2, stream);
    else if (num_skip_vec == 3){
      skip_idx = get_vlc(12, stream);
    }
    else if (num_skip_vec == 2){
      skip_idx = get_flc(1, stream);
    }
    else
      skip_idx = 0;
    decoder_info->bit_count.skip_idx[stat_frame_type] += (stream->bitcnt - bit_start);

    block_info->num_skip_vec = num_skip_vec;
    block_info->block_param.skip_idx = skip_idx;

    if (skip_idx == num_skip_vec)
      mv = mv_skip[0];
    else
      mv = mv_skip[skip_idx];
    mv_arr[0] = mv;
    mv_arr[1] = mv;
    mv_arr[2] = mv;
    mv_arr[3] = mv;

    block_info->block_param.ref_idx0 = skip_candidates[skip_idx].ref_idx0;
    block_info->block_param.ref_idx1 = skip_candidates[skip_idx].ref_idx1;
    for (int i = 0; i < 4; i++) {
      mv_arr0[i] = skip_candidates[skip_idx].mv0;
      mv_arr1[i] = skip_candidates[skip_idx].mv1;
    }
    block_info->block_param.dir = skip_candidates[skip_idx].bipred_flag;
  }
  else if (mode == MODE_MERGE){
    /* Derive skip vector candidates and number of skip vector candidates from neighbour blocks */
    mv_t mv_skip[MAX_NUM_SKIP];
    int num_skip_vec,skip_idx;
    inter_pred_t merge_candidates[MAX_NUM_SKIP];
    num_skip_vec = TEMPLATE(get_mv_merge)(ypos, xpos, width, height, size, size, 1 << decoder_info->log2_sb_size, decoder_info->deblock_data, merge_candidates);
    for (int idx = 0; idx < num_skip_vec; idx++) {
      mv_skip[idx] = merge_candidates[idx].mv0;
    }
    /* Decode skip index */
    if (num_skip_vec == 4)
      skip_idx = get_flc(2, stream);
    else if (num_skip_vec == 3){
      skip_idx = get_vlc(12, stream);
    }
    else if (num_skip_vec == 2){
      skip_idx = get_flc(1, stream);
    }
    else
      skip_idx = 0;
    decoder_info->bit_count.skip_idx[stat_frame_type] += (stream->bitcnt - bit_start);

    block_info->num_skip_vec = num_skip_vec;
    block_info->block_param.skip_idx = skip_idx;

    if (skip_idx == num_skip_vec)
      mv = mv_skip[0];
    else
      mv = mv_skip[skip_idx];
    mv_arr[0] = mv;
    mv_arr[1] = mv;
    mv_arr[2] = mv;
    mv_arr[3] = mv;

    block_info->block_param.ref_idx0 = merge_candidates[skip_idx].ref_idx0;
    block_info->block_param.ref_idx1 = merge_candidates[skip_idx].ref_idx1;
    for (int i = 0; i < 4; i++) {
      mv_arr0[i] = merge_candidates[skip_idx].mv0;
      mv_arr1[i] = merge_candidates[skip_idx].mv1;
    }
    block_info->block_param.dir = merge_candidates[skip_idx].bipred_flag;
  }
  else if (mode==MODE_INTER){
    int ref_idx;

    if (decoder_info->pb_split){
      /* Decode PU partition */
      pb_part = get_vlc(13, stream);
    }
    else{
      pb_part = 0;
    }
    block_info->block_param.pb_part = pb_part;
    if (decoder_info->frame_info.num_ref > 1){
      ref_idx = decoder_info->ref_idx;
    }
    else{
      ref_idx = 0;
    }

    //if (mode==MODE_INTER)
    decoder_info->bit_count.size_and_ref_idx[stat_frame_type][log2i(size)-3][ref_idx] += 1;

    mvp = TEMPLATE(get_mv_pred)(ypos,xpos,width,height,size,size,1<<decoder_info->log2_sb_size,ref_idx,decoder_info->deblock_data);

    /* Deode motion vectors for each prediction block */
    mv_t mvp2 = mvp;

    if (pb_part==0){
      read_mv(stream,&mv_arr[0],&mvp2);
      mv_arr[1] = mv_arr[0];
      mv_arr[2] = mv_arr[0];
      mv_arr[3] = mv_arr[0];
    }
    else if(pb_part==1){ //HOR
      read_mv(stream,&mv_arr[0],&mvp2);
      mvp2 = mv_arr[0];
      read_mv(stream,&mv_arr[2],&mvp2);
      mv_arr[1] = mv_arr[0];
      mv_arr[3] = mv_arr[2];
    }
    else if(pb_part==2){ //VER
      read_mv(stream,&mv_arr[0],&mvp2);
      mvp2 = mv_arr[0];
      read_mv(stream,&mv_arr[1],&mvp2);
      mv_arr[2] = mv_arr[0];
      mv_arr[3] = mv_arr[1];
    }
    else{
      read_mv(stream,&mv_arr[0],&mvp2);
      mvp2 = mv_arr[0];
      read_mv(stream,&mv_arr[1],&mvp2);
      read_mv(stream,&mv_arr[2],&mvp2);
      read_mv(stream,&mv_arr[3],&mvp2);
    }
    decoder_info->bit_count.mv[stat_frame_type] += (stream->bitcnt - bit_start);
    block_info->block_param.ref_idx0 = ref_idx;
    block_info->block_param.ref_idx1 = ref_idx;
    block_info->block_param.dir = 0;
  }
  else if (mode==MODE_BIPRED){
    int ref_idx = 0;
    mvp = TEMPLATE(get_mv_pred)(ypos,xpos,width,height,size,size,1 << decoder_info->log2_sb_size, ref_idx,decoder_info->deblock_data);

    /* Deode motion vectors */
    mv_t mvp2 = mvp;

#if BIPRED_PART
    if (decoder_info->pb_split) {
      /* Decode PU partition */
      pb_part = get_vlc(13, stream);
    }
    else {
      pb_part = 0;
    }
#else
    pb_part = 0;
#endif
    block_info->block_param.pb_part = pb_part;

    if (pb_part == 0) {
      read_mv(stream, &mv_arr0[0], &mvp2);
      mv_arr0[1] = mv_arr0[0];
      mv_arr0[2] = mv_arr0[0];
      mv_arr0[3] = mv_arr0[0];
    }
    else {
      mv_arr0[0] = mvp2;
      mv_arr0[1] = mvp2;
      mv_arr0[2] = mvp2;
      mv_arr0[3] = mvp2;
    }
    if (decoder_info->bit_count.stat_frame_type == B_FRAME)
      mvp2 = mv_arr0[0];
    if (pb_part == 0) {
      read_mv(stream, &mv_arr1[0], &mvp2);
      mv_arr1[1] = mv_arr1[0];
      mv_arr1[2] = mv_arr1[0];
      mv_arr1[3] = mv_arr1[0];
    }
    else if (pb_part == 1) { //HOR
      read_mv(stream, &mv_arr1[0], &mvp2);
      mvp2 = mv_arr1[0];
      read_mv(stream, &mv_arr1[2], &mvp2);
      mv_arr1[1] = mv_arr1[0];
      mv_arr1[3] = mv_arr1[2];
    }
    else if (pb_part == 2) { //VER
      read_mv(stream, &mv_arr1[0], &mvp2);
      mvp2 = mv_arr1[0];
      read_mv(stream, &mv_arr1[1], &mvp2);
      mv_arr1[2] = mv_arr1[0];
      mv_arr1[3] = mv_arr1[1];
    }
    else {
      read_mv(stream, &mv_arr1[0], &mvp2);
      mvp2 = mv_arr1[0];
      read_mv(stream, &mv_arr1[1], &mvp2);
      read_mv(stream, &mv_arr1[2], &mvp2);
      read_mv(stream, &mv_arr1[3], &mvp2);
    }

    if (decoder_info->bit_count.stat_frame_type == B_FRAME) {
      block_info->block_param.ref_idx0 = 0;
      block_info->block_param.ref_idx1 = 1;
      if (decoder_info->frame_info.interp_ref > 0) {
        block_info->block_param.ref_idx0 += 1;
        block_info->block_param.ref_idx1 += 1;
      }
    }
    else{
      if (decoder_info->frame_info.num_ref == 2) {
        int code = get_vlc(13, stream);
        block_info->block_param.ref_idx0 = (code >> 1) & 1;
        block_info->block_param.ref_idx1 = (code >> 0) & 1;
      }
      else {
        int code = get_vlc(10, stream);
        block_info->block_param.ref_idx0 = (code >> 2) & 3;
        block_info->block_param.ref_idx1 = (code >> 0) & 3;
      }
    }
    block_info->block_param.dir = 2;
    int combined_ref = block_info->block_param.ref_idx0 * decoder_info->frame_info.num_ref + block_info->block_param.ref_idx1;
    decoder_info->bit_count.bi_ref[stat_frame_type][combined_ref] += 1;
    decoder_info->bit_count.mv[stat_frame_type] += (stream->bitcnt - bit_start);
  }

  else if (mode==MODE_INTRA){
    /* Decode intra prediction mode */
    if (decoder_info->frame_info.num_intra_modes<=4){
      intra_mode = get_flc(2, stream);
    }
    else {
      intra_mode = get_vlc(8, stream);
    }

    decoder_info->bit_count.intra_mode[stat_frame_type] += (stream->bitcnt - bit_start);
    decoder_info->bit_count.size_and_intra_mode[stat_frame_type][log2i(size)-3][intra_mode] += 1;

    block_info->block_param.intra_mode = intra_mode;
    for (int i=0;i<4;i++){
      mv_arr[i] = zerovec; //Note: This is necessary for derivation of mvp and mv_skip
    }
    block_info->block_param.ref_idx0 = 0;
    block_info->block_param.ref_idx1 = 0;
    block_info->block_param.dir = -1;
  }


  if (mode!=MODE_SKIP){
    int tmp;
    int cbp_table[8] = {1,0,5,2,6,3,7,4};
    code = 0;

    if (decoder_info->subsample == 400) {
      tb_split = cbp.u = cbp.v = 0;
      cbp.y = get_flc(1,stream);
      if (decoder_info->tb_split_enable && cbp.y) {
        // 0: cbp=split=0, 10: cbp=1,split=0, 11: split=1
        tb_split = get_flc(1,stream);
        cbp.y &= !tb_split;
      }
    } else {
      bit_start = stream->bitcnt;
      code = get_vlc(0,stream);
      int off = (mode == MODE_MERGE) ? 1 : 2;
      if (decoder_info->tb_split_enable) {
        tb_split = code == off;
        if (code > off) code -= 1;
        if (tb_split)
          decoder_info->bit_count.cbp2_stat[0][stat_frame_type][mode-1][log2i(size)-3][8] += 1;
      }
      else{
        tb_split = 0;
      }
    }
    block_info->block_param.tb_split = tb_split;
    decoder_info->bit_count.cbp[stat_frame_type] += (stream->bitcnt - bit_start);

    if (tb_split == 0){
      if (decoder_info->subsample != 400) {
        tmp = 0;
        if (mode==MODE_MERGE){
          if (code==7)
            code = 1;
          else if (code>0)
            code = code+1;
        }
        else {
          if (decoder_info->block_context->cbp == 0 && code < 2) {
            code = 1 - code;
          }
        }
        while (tmp < 8 && code != cbp_table[tmp]) tmp++;
        decoder_info->bit_count.cbp2_stat[max(0,decoder_info->block_context->cbp)][stat_frame_type][mode-1][log2i(size)-3][tmp] += 1;

        cbp.y = ((tmp>>0)&1);
        cbp.u = ((tmp>>1)&1);
        cbp.v = ((tmp>>2)&1);
      }
      block_info->cbp = cbp;

      if (cbp.y){
        bit_start = stream->bitcnt;
        read_coeff(stream,coeff_y,sizeY,coeff_block_type|0);
        decoder_info->bit_count.coeff_y[stat_frame_type] += (stream->bitcnt - bit_start);
      }
      else
        memset(coeff_y,0,sizeY*sizeY*sizeof(int16_t));

      if (cbp.u){
        bit_start = stream->bitcnt;
        read_coeff(stream,coeff_u,sizeC,coeff_block_type|1);
        decoder_info->bit_count.coeff_u[stat_frame_type] += (stream->bitcnt - bit_start);
      }
      else
        memset(coeff_u,0,sizeC*sizeC*sizeof(int16_t));

      if (cbp.v){
        bit_start = stream->bitcnt;
        read_coeff(stream,coeff_v,sizeC,coeff_block_type|1);
        decoder_info->bit_count.coeff_v[stat_frame_type] += (stream->bitcnt - bit_start);
      }
      else
        memset(coeff_v,0,sizeC*sizeC*sizeof(int16_t));
    }
    else{
      if (sizeC > 4){
        int index;
        int16_t *coeff;

        /* Loop over 4 TUs */
        for (index=0;index<4;index++){
          bit_start = stream->bitcnt;
          code = get_vlc(0,stream);
          int tmp = 0;
          while (code != cbp_table[tmp] && tmp < 8) tmp++;
          if (decoder_info->block_context->cbp==0 && tmp < 2)
            tmp = 1-tmp;
          cbp.y = ((tmp>>0)&1);
          cbp.u = ((tmp>>1)&1);
          cbp.v = ((tmp>>2)&1);

          /* Updating statistics for CBP */
          decoder_info->bit_count.cbp[stat_frame_type] += (stream->bitcnt - bit_start);
          decoder_info->bit_count.cbp_stat[stat_frame_type][cbp.y + (cbp.u<<1) + (cbp.v<<2)] += 1;

          /* Decode coefficients for this TU */

          /* Y */
          coeff = coeff_y + index*sizeY/2*sizeY/2;
          if (cbp.y){
            bit_start = stream->bitcnt;
            read_coeff(stream,coeff,sizeY/2,coeff_block_type|0);
            decoder_info->bit_count.coeff_y[stat_frame_type] += (stream->bitcnt - bit_start);
          }
          else{
            memset(coeff,0,sizeY/2*sizeY/2*sizeof(int16_t));
          }

          /* U */
          coeff = coeff_u + index*sizeC/2*sizeC/2;
          if (cbp.u){
            bit_start = stream->bitcnt;
            read_coeff(stream,coeff,sizeC/2,coeff_block_type|1);
            decoder_info->bit_count.coeff_u[stat_frame_type] += (stream->bitcnt - bit_start);
          }
          else{
            memset(coeff,0,sizeC/2*sizeC/2*sizeof(int16_t));
          }

          /* V */
          coeff = coeff_v + index*sizeC/2*sizeC/2;
          if (cbp.v){
            bit_start = stream->bitcnt;
            read_coeff(stream,coeff,sizeC/2,coeff_block_type|1);
            decoder_info->bit_count.coeff_v[stat_frame_type] += (stream->bitcnt - bit_start);
          }
          else{
            memset(coeff,0,sizeC/2*sizeC/2*sizeof(int16_t));
          }
        }
        block_info->cbp.y = 1; //TODO: Do properly with respect to deblocking filter
        block_info->cbp.u = 1;
        block_info->cbp.v = 1;
      }
      else{
        int index;
        int16_t *coeff;

        /* Loop over 4 TUs */
        for (index=0;index<4;index++){
          bit_start = stream->bitcnt;
          cbp.y = get_flc(1, stream);
          decoder_info->bit_count.cbp[stat_frame_type] += (stream->bitcnt - bit_start);

          /* Y */
          coeff = coeff_y + index*sizeY/2*sizeY/2;
          if (cbp.y){
            bit_start = stream->bitcnt;
            read_coeff(stream,coeff,sizeY/2,coeff_block_type|0);
            decoder_info->bit_count.coeff_y[stat_frame_type] += (stream->bitcnt - bit_start);
          }
          else{
            memset(coeff,0,sizeY/2*sizeY/2*sizeof(int16_t));
          }
        }

        bit_start = stream->bitcnt;
        if (decoder_info->subsample != 400) {
          int tmp;
          tmp = get_vlc(13, stream);
          cbp.u = tmp & 1;
          cbp.v = (tmp >> 1) & 1;
        } else
          cbp.u = cbp.v = 0;
        decoder_info->bit_count.cbp[stat_frame_type] += (stream->bitcnt - bit_start);
        if (cbp.u){
          bit_start = stream->bitcnt;
          read_coeff(stream,coeff_u,sizeC,coeff_block_type|1);
          decoder_info->bit_count.coeff_u[stat_frame_type] += (stream->bitcnt - bit_start);
        }
        else
          memset(coeff_u,0,sizeC*sizeC*sizeof(int16_t));
        if (cbp.v){
          bit_start = stream->bitcnt;
          read_coeff(stream,coeff_v,sizeC,coeff_block_type|1);
          decoder_info->bit_count.coeff_v[stat_frame_type] += (stream->bitcnt - bit_start);
        }
        else
          memset(coeff_v,0,sizeC*sizeC*sizeof(int16_t));

        block_info->cbp.y = 1; //TODO: Do properly with respect to deblocking filter
        block_info->cbp.u = 1;
        block_info->cbp.v = 1;
      } //if (size==8)
    } //if (tb_split==0)
  } //if (mode!=MODE_SKIP)
  else{
    tb_split = 0;
    block_info->cbp.y = 0;
    block_info->cbp.u = 0;
    block_info->cbp.v = 0;
  }

  /* Store block data */
  if (mode==MODE_BIPRED){
    memcpy(block_info->block_param.mv_arr0,mv_arr0,4*sizeof(mv_t)); //Used for mv0 coding
    memcpy(block_info->block_param.mv_arr1,mv_arr1,4*sizeof(mv_t)); //Used for mv1 coding
  }
  else if(mode==MODE_SKIP){
    memcpy(block_info->block_param.mv_arr0,mv_arr0,4*sizeof(mv_t)); //Used for mv0 coding
    memcpy(block_info->block_param.mv_arr1,mv_arr1,4*sizeof(mv_t)); //Used for mv1 coding
  }
  else if(mode==MODE_MERGE){
    memcpy(block_info->block_param.mv_arr0,mv_arr0,4*sizeof(mv_t)); //Used for mv0 coding
    memcpy(block_info->block_param.mv_arr1,mv_arr1,4*sizeof(mv_t)); //Used for mv1 coding
  }
  else{
    memcpy(block_info->block_param.mv_arr0,mv_arr,4*sizeof(mv_t)); //Used for mv0 coding
    memcpy(block_info->block_param.mv_arr1,mv_arr,4*sizeof(mv_t)); //Used for mv1 coding
  }
  block_info->block_param.mode = mode;
  block_info->block_param.tb_split = tb_split;

  int bwidth = min(size,width - xpos);
  int bheight = min(size,height - ypos);

  /* Update mode and block size statistics */
  decoder_info->bit_count.mode[stat_frame_type][mode] += (bwidth/MIN_BLOCK_SIZE * bheight/MIN_BLOCK_SIZE);
  decoder_info->bit_count.size[stat_frame_type][log2i(size)-3] += (bwidth/MIN_BLOCK_SIZE * bheight/MIN_BLOCK_SIZE);
  decoder_info->bit_count.size_and_mode[stat_frame_type][log2i(size)-3][mode] += (bwidth/MIN_BLOCK_SIZE * bheight/MIN_BLOCK_SIZE);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Protected extension syntax                                         */
/* ------------------------------------------------------------------ */

static unsigned int pget(decoder_info_t *di, stream_t *s, int n)
{
  if (stream_bits_left(s) < n) {
    di->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
    return 0;
  }
  return get_flc(n, s);
}

typedef struct
{
  stream_t *s;
  int error;
} prot_reader_t;

static unsigned int prot_read(void *ctx, int n)
{
  prot_reader_t *r = (prot_reader_t *)ctx;
  if (stream_bits_left(r->s) < n) {
    r->error = 1;
    return 0;
  }
  return get_flc(n, r->s);
}

static int read_se(decoder_info_t *di, stream_t *s, prot_reader_t *rd)
{
  int value = protect_se_decode(prot_read, rd, &rd->error);
  if (rd->error)
    di->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
  return value;
}

int read_protect_frame_map(decoder_info_t *decoder_info, stream_t *stream)
{
  protect_map_t *map = &decoder_info->protect;
  int units = (decoder_info->width / 8) * (decoder_info->height / 8);
  int frame = decoder_info->frame_info.display_frame_num;
  int i;

  if (!decoder_info->protect_enabled || units <= 0)
    return 1;

  if (map->units == NULL) {
    protect_init(map);
    map->width = decoder_info->width;
    map->height = decoder_info->height;
    map->units_w = decoder_info->width / 8;
    map->units_h = decoder_info->height / 8;
    map->frames = 0;
    decoder_info->protect_cap_frames = 8;
    map->units = (uint8_t *)malloc((size_t)decoder_info->protect_cap_frames * units);
    if (!map->units) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      return 1;
    }
  }

  if (frame >= decoder_info->protect_cap_frames) {
    int new_cap = decoder_info->protect_cap_frames * 2;
    uint8_t *grown = (uint8_t *)realloc(map->units, (size_t)new_cap * units);
    if (!grown) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      return 1;
    }
    map->units = grown;
    decoder_info->protect_cap_frames = new_cap;
  }

  for (i = 0; i < units; i++) {
    if (stream_bits_left(stream) < 1) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      return 1;
    }
    map->units[(size_t)frame * units + i] = (uint8_t)get_flc(1, stream);
  }
  if (frame >= map->frames)
    map->frames = frame + 1;
  return 0;
}

/* Intra prediction for a protected leaf, reading the current reconstruction
 * of already coded neighbors exactly like the legacy decoder. */
static void protect_dec_intra(decoder_info_t *di, int ypos, int xpos, int sub,
                              intra_mode_t mode, SAMPLE *py, SAMPLE *pu, SAMPLE *pv)
{
  yuv_frame_t *rec = di->rec;
  int yc = ypos >> sub, xc = xpos >> sub;
  int sb_size = 1 << di->log2_sb_size;
  int upright = get_upright_available(ypos, xpos, 8, 8, di->width, di->height, sb_size);
  int downleft = get_downleft_available(ypos, xpos, 8, 8, di->width, di->height, sb_size);
  SAMPLE *left = (SAMPLE *)thor_alloc((2 * MAX_TR_SIZE + 2) * sizeof(SAMPLE), 32) + 1;
  SAMPLE *top = (SAMPLE *)thor_alloc((2 * MAX_TR_SIZE + 2) * sizeof(SAMPLE), 32) + 1;
  SAMPLE top_left;

/* Protected streams are 8-bit only, so the extension uses the explicit
 * low-bitdepth prediction entry points. */
  make_top_and_left_lbd(left, top, &top_left, &rec->y[ypos * rec->stride_y + xpos],
                              rec->stride_y, NULL, 0, 0, 0, ypos, xpos, 8,
                              upright, downleft, 0, di->bitdepth);
  get_intra_prediction_lbd(left, top, top_left, ypos, xpos, 8, py, 8, mode, di->bitdepth);

  make_top_and_left_lbd(left, top, &top_left, &rec->u[yc * rec->stride_c + xc],
                              rec->stride_c, NULL, 0, 0, 0, yc, xc, 4,
                              upright, downleft, 0, di->bitdepth);
  get_intra_prediction_lbd(left, top, top_left, yc, xc, 4, pu, 4, mode, di->bitdepth);

  make_top_and_left_lbd(left, top, &top_left, &rec->v[yc * rec->stride_c + xc],
                              rec->stride_c, NULL, 0, 0, 0, yc, xc, 4,
                              upright, downleft, 0, di->bitdepth);
  get_intra_prediction_lbd(left, top, top_left, yc, xc, 4, pv, 4, mode, di->bitdepth);

  thor_free(left - 1);
  thor_free(top - 1);
}

static void protect_dec_inter(decoder_info_t *di, int ypos, int xpos, int ref_idx, mv_t mv,
                              SAMPLE *py, SAMPLE *pu, SAMPLE *pv)
{
  int slot = di->frame_info.ref_array[ref_idx];
  yuv_frame_t *ref = slot >= 0 ? di->ref[slot] : di->interp_frames[0];
  int sign = ref->frame_num > di->rec->frame_num;
  block_pos_t bp;
  mv_t mvs[4];
  int i;
  memset(&bp, 0, sizeof(bp));
  bp.size = 8;
  bp.bwidth = bp.bheight = 8;
  bp.sb_size = 1 << di->log2_sb_size;
  bp.xpos = xpos;
  bp.ypos = ypos;
  for (i = 0; i < 4; i++)
    mvs[i] = mv;
  get_inter_prediction_yuv_lbd(ref, py, pu, pv, &bp, mvs, sign,
                                     di->width, di->height, 0, 0, di->bitdepth);
}

static void protect_deblock_fill(decoder_info_t *di, int ypos, int xpos,
                                 block_mode_t mode, const cbp_t *cbp, int ref_idx, mv_t mv)
{
  int block_posy = ypos / MIN_PB_SIZE;
  int block_posx = xpos / MIN_PB_SIZE;
  int block_stride = di->width / MIN_PB_SIZE;
  int m, n;
  for (m = 0; m < 8 / MIN_PB_SIZE; m++) {
    for (n = 0; n < 8 / MIN_PB_SIZE; n++) {
      int block_index = (block_posy + m) * block_stride + (block_posx + n);
      di->deblock_data[block_index].cbp = *cbp;
      di->deblock_data[block_index].tb_split = 0;
      di->deblock_data[block_index].pb_part = PART_NONE;
      di->deblock_data[block_index].size = 8;
      di->deblock_data[block_index].mode = mode;
      di->deblock_data[block_index].inter_pred.mv0 = mv;
      di->deblock_data[block_index].inter_pred.mv1 = mv;
      di->deblock_data[block_index].inter_pred.ref_idx0 = ref_idx;
      di->deblock_data[block_index].inter_pred.ref_idx1 = ref_idx;
      di->deblock_data[block_index].inter_pred.bipred_flag = 0;
    }
  }
}

int decode_protect_leaf(decoder_info_t *decoder_info, stream_t *stream, int ypos, int xpos, int sub)
{
  prot_reader_t rd;
  rd.s = stream;
  rd.error = 0;

  SAMPLE *py = (SAMPLE *)thor_alloc(64 * sizeof(SAMPLE), 32);
  SAMPLE *pu = (SAMPLE *)thor_alloc(16 * sizeof(SAMPLE), 32);
  SAMPLE *pv = (SAMPLE *)thor_alloc(16 * sizeof(SAMPLE), 32);
  int16_t ry[64], ru[16], rv[16];
  int i;
  block_mode_t mode;
  intra_mode_t intra_mode = MODE_DC;
  int ref_idx = 0;
  mv_t mv;
  mv.x = mv.y = 0;
  cbp_t cbp;
  cbp.y = cbp.u = cbp.v = 0;

  int is_inter = pget(decoder_info, stream, 1);
  if (decoder_info->error)
    goto fail;

  if (!is_inter) {
    mode = MODE_INTRA;
    intra_mode = (intra_mode_t)pget(decoder_info, stream, 4);
    if (decoder_info->error)
      goto fail;
    if (intra_mode >= decoder_info->frame_info.num_intra_modes ||
        intra_mode >= MAX_NUM_INTRA_MODES) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      goto fail;
    }
    protect_dec_intra(decoder_info, ypos, xpos, sub, intra_mode, py, pu, pv);
  }
  else {
    if (decoder_info->frame_info.frame_type == I_FRAME) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__); /* Inter syntax is illegal in an I frame. */
      goto fail;
    }
    mode = MODE_INTER;
    ref_idx = pget(decoder_info, stream, 2);
    if (decoder_info->error)
      goto fail;
    if (ref_idx >= decoder_info->frame_info.num_ref) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      goto fail;
    }
    if (decoder_info->frame_info.ref_array[ref_idx] < 0) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__); /* Only real L0 references are allowed. */
      goto fail;
    }
    mv.x = read_se(decoder_info, stream, &rd); /* Horizontal first */
    mv.y = read_se(decoder_info, stream, &rd);
    if (decoder_info->error)
      goto fail;
    if (!protect_mv_valid(mv.x, mv.y)) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      goto fail;
    }
    protect_dec_inter(decoder_info, ypos, xpos, ref_idx, mv, py, pu, pv);
  }

  /* Exact residuals in Y, U, V raster order. */
  for (i = 0; i < 64; i++) {
    ry[i] = (int16_t)read_se(decoder_info, stream, &rd);
    if (decoder_info->error)
      goto fail;
    if (!protect_residual_valid(ry[i])) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      goto fail;
    }
    cbp.y |= (ry[i] != 0);
  }
  for (i = 0; i < 16; i++) {
    ru[i] = (int16_t)read_se(decoder_info, stream, &rd);
    if (decoder_info->error)
      goto fail;
    if (!protect_residual_valid(ru[i])) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      goto fail;
    }
    cbp.u |= (ru[i] != 0);
  }
  for (i = 0; i < 16; i++) {
    rv[i] = (int16_t)read_se(decoder_info, stream, &rd);
    if (decoder_info->error)
      goto fail;
    if (!protect_residual_valid(rv[i])) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      goto fail;
    }
    cbp.v |= (rv[i] != 0);
  }

  /* Reconstruct and validate every sample before committing it. */
  yuv_frame_t *rec = decoder_info->rec;
  for (i = 0; i < 64; i++) {
    int yy = i / 8, xx = i % 8;
    if (!protect_recon_valid(py[i], ry[i])) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      goto fail;
    }
    rec->y[(ypos + yy) * rec->stride_y + (xpos + xx)] = (SAMPLE)(py[i] + ry[i]);
  }
  for (i = 0; i < 16; i++) {
    int yy = i / 4, xx = i % 4;
    int yc = ypos >> sub, xc = xpos >> sub;
    if (!protect_recon_valid(pu[i], ru[i]) || !protect_recon_valid(pv[i], rv[i])) {
      decoder_info->error = 1; fprintf(stderr,"ERR %s:%d\n",__FILE__,__LINE__);
      goto fail;
    }
    rec->u[(yc + yy) * rec->stride_c + (xc + xx)] = (SAMPLE)(pu[i] + ru[i]);
    rec->v[(yc + yy) * rec->stride_c + (xc + xx)] = (SAMPLE)(pv[i] + rv[i]);
  }

  protect_deblock_fill(decoder_info, ypos, xpos, mode, &cbp, ref_idx, mv);

  thor_free(py);
  thor_free(pu);
  thor_free(pv);
  return 0;

fail:
  thor_free(py);
  thor_free(pu);
  thor_free(pv);
  return 1;
}
