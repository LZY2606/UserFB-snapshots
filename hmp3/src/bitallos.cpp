/* ***** BEGIN LICENSE BLOCK *****  
 * Source last modified: $Id: bitallos.cpp,v 1.2 2005/08/09 20:43:41 karll Exp $ 
 *   
 * Portions Copyright (c) 1995-2005 RealNetworks, Inc. All Rights Reserved.  
 *       
 * The contents of this file, and the files included with this file, 
 * are subject to the current version of the RealNetworks Public 
 * Source License (the "RPSL") available at 
 * http://www.helixcommunity.org/content/rpsl unless you have licensed 
 * the file under the current version of the RealNetworks Community 
 * Source License (the "RCSL") available at 
 * http://www.helixcommunity.org/content/rcsl, in which case the RCSL 
 * will apply. You may also obtain the license terms directly from 
 * RealNetworks.  You may not use this file except in compliance with 
 * the RPSL or, if you have a valid RCSL with RealNetworks applicable 
 * to this file, the RCSL.  Please see the applicable RPSL or RCSL for 
 * the rights, obligations and limitations governing use of the 
 * contents of the file. 
 *   
 * This file is part of the Helix DNA Technology. RealNetworks is the 
 * developer of the Original Code and owns the copyrights in the 
 * portions it created. 
 *   
 * This file, and the files included with this file, is distributed 
 * and made available on an 'AS IS' basis, WITHOUT WARRANTY OF ANY 
 * KIND, EITHER EXPRESS OR IMPLIED, AND REALNETWORKS HEREBY DISCLAIMS 
 * ALL SUCH WARRANTIES, INCLUDING WITHOUT LIMITATION, ANY WARRANTIES 
 * OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, QUIET 
 * ENJOYMENT OR NON-INFRINGEMENT. 
 *  
 * Technology Compatibility Kit Test Suite(s) Location:  
 *    http://www.helixcommunity.org/content/tck  
 *  
 * Contributor(s):  
 *   
 * ***** END LICENSE BLOCK ***** */  

#include "bitallos.h"
#include "cnttab.h"     // huffman table selection, shared with long blocks
#include "htable.h"     // fixed huffman code tables

extern "C"
{
    extern int iframe; // for testing

    // long block bit counters (cnt.c), reused for the long portion
    typedef struct
    {
        int bits;
        int index;
    }
    BI_L;
    BI_L CountBits0 ( void *table, int ix[], int n );
    BI_L CountBits1 ( void *table, int ix[], int n );
    BI_L CountBits2 ( void *table, int ix[], int n );
    BI_L CountBits3 ( void *table, int ix[], int n );
    BI_L CountBits4 ( void *table, int ix[], int n );
    BI_L CountBits5 ( void *table, int ix[], int n );
    BI_L CountBitsQuad ( int ix[], int nquads );
}

static int cnt1, cnt2, cnt3, cnt4, cnt5, cnt6, cnt7, cnt8, cnt9;// test vars
static int cnt10, cnt11, cnt12, cnt13, cnt14, cnt15, cnt16;     // test vars

static const int sf_limit[2][12] = {
    {   // scale = 0
        31, 31, 31, 31, 31, 31,
	15, 15, 15, 15, 15, 15,
    },
    {   // scale = 1 
        62, 62, 62, 62, 62, 62,    // use 62 & 30 or 63 & 31 ??
	30, 30, 30, 30, 30, 30,
    },
};

static int sf_upper_limit[2][12] = {    // limit[scale]
    {   // scale = 0,
        30, 30, 30, 30, 30, 30,
	14, 14, 14, 14, 14, 14,
    },
    {   // scale = 1 
        60, 60, 60, 60, 60, 60,
	28, 28, 28, 28, 28, 28,
    },
};

// ATTENTION this will be overwritten later
static int sf_lower_limit[12] = {       // with no preemp limit is 0
    0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0,
};

//----------

/*---------------------------------------------------------------*/

///////////////////////////////////////////////////////////////////////////////
// Public Functions
///////////////////////////////////////////////////////////////////////////////
CBitAlloShort::CBitAlloShort (  ):
ms_count ( 0 ), ill_is_pos ( 7 ), int_dummy ( 0 )
{
    nsf[0] = nsf[1] = 12;

    memset ( xsxx, 0, sizeof ( xsxx ) );
    memset ( Noise0, 0, sizeof ( Noise0 ) );
    memset ( NT, 0, sizeof ( NT ) );
    memset ( Noise, 0, sizeof ( Noise ) );
    memset ( x34max, 0, sizeof ( x34max ) );
    memset ( ixmax, 0, sizeof ( ixmax ) );
    memset ( ix10xmax, 0, sizeof ( ix10xmax ) );
    memset ( gzero, 0, sizeof ( gzero ) );
    memset ( gmin, 0, sizeof ( gmin ) );
    memset ( gsf, 0, sizeof ( gsf ) );
    memset ( sf, 0, sizeof ( sf ) );
    memset ( G, 0, sizeof ( G ) );
    memset ( active_sf, 0, sizeof ( active_sf ) );
    memset ( x34, 0, sizeof ( x34 ) );
    memset ( ix, 0, sizeof ( ix ) );
    memset ( signx, 0, sizeof ( signx ) );
    memset ( ix10x, 0, sizeof ( ix10x ) );
    memset ( scalefactor_scale, 0, sizeof ( scalefactor_scale ) );
    memset ( snr, 0, sizeof ( snr ) );

}

CBitAlloShort::~CBitAlloShort (  )
{
}

/*===============================================================*/
void
CBitAlloShort::ba_out_stats (  )        // test routine
{
    cnt1 = call_count;
    cnt2 = ms_count;
    fprintf(stderr, "\n ba short %6d %6d %6d %6d %6d %6d %6d %6d %6d",
             cnt1, cnt2, cnt3, cnt4, cnt5, cnt6, cnt7, cnt8, cnt9 );
    fprintf(stderr, "\n ba short  cnt10  %6d %6d %6d %6d %6d %6d %6d",
             cnt10, cnt11, cnt12, cnt13, cnt14, cnt15, cnt16 );
}

/*===============================================================*/
int
CBitAlloShort::BitAlloInit ( BA_CONTROL & bac )
{
    int i, k, w;

    call_count = 0;
    ms_count = 0;
    huff_bits[0] = huff_bits[1] = 0;

    vbr_flag = bac.vbr_flag;
    h_id = bac.h_id;    // mpeg1=1
    is_flag = bac.is_flag;      // intensity stereo

    if ( h_id )
        ill_is_pos = 7;
    else
        ill_is_pos = 999;

// passed band_limit are in terms of long block bands
    L3init_gen_band_table_short ( nBand_s );
    L3init_gen_band_table_long ( mix_nBand_l_full );
    nsf[0] = L3init_sfbs_limit2 ( bac.band_limit_left / 3 - 10 );
    nsf[1] = L3init_sfbs_limit2 ( bac.band_limit_right / 3 - 10 );

    for ( k = 0, i = 0; i < 13; i++ )
    {
        startBand_s[i] = k;
        k += nBand_s[i];
    }
    startBand_s[i] = k;

    nbmax3[0] = nbmax2[0] = nbmax[0] = startBand_s[nsf[0]];
    nbmax3[1] = nbmax2[1] = nbmax[1] = startBand_s[nsf[1]];

    for ( i = 0; i < 12; i++ )
    {
        look_log_cbwmb[i] =
            ( int ) ( 100.0f * dbLog ( ( float ) nBand_s[i] ) );
    }

    gz_con1B = 0.017716950f;    // gz_con1B from AAC 
    gz_con2B = ( 104.585000f - 100.0f + 8.0f ); // aac_g_off = 100, mp3_goff = 8

    for ( i = 0; i < 12; i++ )
        taperNT[i] = 0;
//if( h_id == 1 ) {      // mpeg1
//    for(i=6;i<12;i++) {
//        taperNT[i] = 100 + HX_MIN(150, 2*20*(i-6));
//        taperNT[i] = 0;
//    }
//}
//else {                // mpeg2 (provisons for)
//    for(i=6;i<12;i++) {
//        taperNT[i] = 100 + HX_MIN(150, 2*20*(i-6));
//        taperNT[i] = 0;
//    }
//}

// MNR initial MNR in mb, 1db = 100mb
    initialMNR = MNR = MNR + bac.MNRbias;

    for ( w = 0; w < 3; w++ )
    {
        for ( i = 0; i < 12; i++ )
        {
            active_sf[0][w][i] = active_sf[1][w][i] = 0;
            sf[0][w][i] = sf[1][w][i] = 0;
            ixmax[0][w][i] = ixmax[1][w][i] = 0;
        }
    }

    return 0;
}

//==================================================================
int
CBitAlloShort::BitAllo ( float xr_arg[][3][192],
                         SIG_MASK sm_arg[][3][12],
                         int ch_arg, int nchan_arg,
                         int min_bits_arg, int target_bits_arg,
                         int max_bits_arg, int bit_pool_arg,
                         SCALEFACT sf_out[], GR gr_data[], int ix_arg[][576],
                         unsigned char signx_arg[][576], int ms_flag_arg,
                         int MNR_arg )
{
    int ch, k, i, j, w, n1, n2, n;

    MNR = MNR_arg;      // mnr controlled by caller
    if ( h_id == 0 )
    {   // mpeg2
        MNR = HX_MIN ( MNR, 850 ); // limit mnr to avoid constant bit limiting 
    }

    call_count++;
    if ( ms_flag_arg )
        ms_count++;

    ms_flag = ms_flag_arg;
    xr = xr_arg;
    nchan = nchan_arg;

    maxBits = HX_MIN ( 4000 * nchan, max_bits_arg );       /* must not exceed */
    /* 4000*nchan is for part23 */
    minTargetBits = min_bits_arg;
    if ( minTargetBits < 0 )
        minTargetBits = 0;
    TargetBits = target_bits_arg;
    PoolBits = bit_pool_arg;

// if vbr, callers set TargetBits to max steady state bitrate
    maxTargetBits = TargetBits + ( ( 614 * PoolBits ) >> 10 );  // 2/2/99
// let shorts use more of max
    maxTargetBits = ( maxBits + maxTargetBits ) >> 1;

    maxTargetBits = HX_MIN ( maxBits, maxTargetBits );     // 1/28/99

    if ( ms_flag )
        startup_ms ( sm_arg, signx );
    else
        startup ( sm_arg, signx );

//-----------------------

/* null frame */
    if ( activeBands <= 0 )
    {
        for ( ch = 0; ch < nchan; ch++ )
        {
            gr_data[ch].global_gain = 0;
            gr_data[ch].window_switching_flag = 1;
            gr_data[ch].block_type = 2;
            gr_data[ch].mixed_block_flag = 0;
            gr_data[ch].preflag = 0;
            gr_data[ch].scalefac_scale = 0;
            gr_data[ch].table_select[0] = 0;
            gr_data[ch].table_select[1] = 0;
            gr_data[ch].table_select[2] = 0;
            gr_data[ch].subblock_gain[0] = 0;
            gr_data[ch].subblock_gain[1] = 0;
            gr_data[ch].subblock_gain[2] = 0;
            gr_data[ch].big_values = 0;
            gr_data[ch].region0_count = 0;
            gr_data[ch].region1_count = 0;
            gr_data[ch].count1table_select = 0; // changed to 0 10/27/98
            gr_data[ch].aux_nquads = 0;
            gr_data[ch].aux_bits = 0;   /* zero huff bits */
            gr_data[ch].aux_not_null = 0;
            gr_data[ch].aux_nreg[0] = 0;
            gr_data[ch].aux_nreg[1] = 0;
            gr_data[ch].aux_nreg[2] = 0;
            for ( w = 0; w < 3; w++ )
            {
                for ( j = 0; j < 12; j++ )
                    sf_out[ch].s[w][j] = 0;
            }
        }
        FeedbackBits = 0;
        return FeedbackBits;
    }
//------------------------

    allocate (  );

/*------- return data --------*/

    if ( ms_flag )
    {   // compensate for lack of sqrt(2) scaling
        GG[0] -= 2;
        GG[1] -= 2;
    }

    GG[0] = HX_MAX ( GG[0], 0 );
    GG[1] = HX_MAX ( GG[1], 0 );

    for ( ch = 0; ch < nchan; ch++ )
    {
        gr_data[ch].global_gain = GG[ch] + ( 4 * 32 + 14 );
        if ( gr_data[ch].global_gain > 255 )
            gr_data[ch].global_gain = 255;
        gr_data[ch].window_switching_flag = 1;
        gr_data[ch].block_type = 2;
        gr_data[ch].mixed_block_flag = 0;
        gr_data[ch].preflag = 0;
        gr_data[ch].scalefac_scale = scalefactor_scale[ch];
        gr_data[ch].aux_bits = huff_bits[ch];   /* huff bits */
        gr_data[ch].aux_not_null = huff_bits[ch];       /* huff bits */
        gr_data[ch].subblock_gain[0] = subblock_gain[ch][0] >> 3;
        gr_data[ch].subblock_gain[1] = subblock_gain[ch][1] >> 3;
        gr_data[ch].subblock_gain[2] = subblock_gain[ch][2] >> 3;
        output_subdivide2 ( &gr_data[ch], ch );
    }

//gr_data[0].global_gain = HX_MAX(0, gr_data[0].global_gain-30);  // test test test
//gr_data[1].global_gain = HX_MAX(0, gr_data[1].global_gain-30);  // test test test

    if ( is_flag )
    {   // intensity - must encode right sf even if huff_bit = 0
        gr_data[1].aux_not_null = 1;
    }

// scale factors
    output_sf ( sf_out );

// spectral data - reordered for huff coding
    for ( ch = 0; ch < nchan; ch++ )
    {
        memset ( ix_arg[ch], 0, 576 * sizeof ( int ) );
        k = 0;
        // big region
        n = save[ch].cbreg[1];  // to end of big region
        for ( i = 0; i < n; i++ )
        {
            n1 = startBand_s[i];
            n2 = startBand_s[i + 1];
            for ( w = 0; w < 3; w++ )
            {
                for ( j = n1; j < n2; j++ )
                {
                    ix_arg[ch][k] = ix[ch][w][j];
                    signx_arg[ch][k] = signx[ch][w][j];
                    k++;
                }
            }
        }
        // quad region - 
        n = save[ch].cbreg[2];  // to end of quad region
        for ( ; i < n; i++ )
        {
            n1 = startBand_s[i];
            n2 = startBand_s[i + 1];
            for ( w = 0; w < 3; w++ )
            {
                for ( j = n1; j < n2; j++ )
                {
                    ix_arg[ch][k] = ix[ch][w][j];
                    signx_arg[ch][k] = signx[ch][w][j];
                    k++;
                }
            }
        }
    }

    return FeedbackBits;
}

///////////////////////////////////////////////////////////////////////////////
// Private Functions
///////////////////////////////////////////////////////////////////////////////

/*===============================================================*/
int
CBitAlloShort::ms_correlation2Short ( float x[2][3][192] )
{
    int i, j, k, n, w;
    float a, b;
    float s0, s1;
    int d;
    int r;

    d = 0;
    for ( w = 0; w < 3; w++ )
    {
        k = 0;
        for ( i = 0; i < nsf[0]; i++ )
        {
            n = nBand_s[i];
            s0 = s1 = 0.0f;
            for ( j = 0; j < n; j++, k++ )
            {
                a = x[0][w][k] * x[0][w][k];
                b = x[1][w][k] * x[1][w][k];
                s0 += ( a + b );
                a = ( float ) fabs ( a - b );
                s1 += a;
            }
            if ( s1 > 0.80 * s0 )
            {
                d++;
            }
            if ( s1 > 0.95 * s0 )
                d += 2;
        }
    }

    r = ( nsf[0] - d );

    r = r << 10;        // 10/4/00 scale to aprox magnitude of long 
    // for equal weight in mpeg-2 frames;
    return r;
}

/*---------------------------------------------------------------*/
void
CBitAlloShort::output_sf ( SCALEFACT sf_out[] )
{
    int i, ch, w;

/* convert to encoded sf */

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            /* adjust scaling */
            if ( scalefactor_scale[ch] == 0 )
            {
                for ( i = 0; i < nsf[ch]; i++ )
                    sf[ch][w][i] >>= 1;
            }
            else
            {
                for ( i = 0; i < nsf[ch]; i++ )
                    sf[ch][w][i] >>= 2;
            }
        }
    }

// for joint set is_pos in null sf bands
//if( is_flag ) {
//    for(i=nsf[1]-1;i>=0;i--) {
//        if( ixmax[1][i] > 0 ) break;
//        sf[1][i] = ill_is_pos;   // set illegal is_pos
//    }
//}

/* return scale factors, (sf[i] = 0 beyond nsf[ch] or joint is pos) */
    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            for ( i = 0; i < 12; i++ )
                sf_out[ch].s[w][i] = sf[ch][w][i];
        }
    }

}

/*---------------------------------------------------------------*/
void
CBitAlloShort::startup ( SIG_MASK sm[][3][12], unsigned char signx[][3][192] )
{
    int i, n, ch, w;
    float *x, *y;
    unsigned char *s;
    int mask;
    int mnr;
    int tsnr;

    mnr = MNR;

// compute sign and xsxx
    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            x = xr[ch][w];
            s = signx[ch][w];
            for ( i = 0; i < nsf[ch]; i++ )
            {
                n = nBand_s[i];
                xsxx[ch][w][i] = vect_sign_sxx ( x, s, n );
                x += n;
                s += n;
            }
        }
    }

//-------------------------------------------
// compute Mask in db and NT (noise target)
    activeBands = 0;
    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            for ( i = 0; i < nsf[ch]; i++ )
            {
                Noise0[ch][w][i] =
                    mbLogB ( xsxx[ch][w][i] ) - look_log_cbwmb[i];
                if ( Noise0[ch][w][i] < -2000 )
                {
                    NT[ch][w][i] = Noise0[ch][w][i] + 1000;
                    snr[ch][w][i] = -1000;
                }
                else
                {
                    mask =
                        ( mbLogB ( sm[ch][w][i].mask ) - look_log_cbwmb[i] );
                    NT[ch][w][i] = mask - mnr + taperNT[i];     // noise target
                    // dropout prevention
                    tsnr = Noise0[ch][w][i] - NT[ch][w][i];
                    if ( tsnr < 300 )
                    {   // [-500,300] -> [0,300]
                        tsnr = 187 + ( ( 3 * tsnr ) >> 3 ) - tsnr;
                        NT[ch][w][i] -= tsnr;
                    }
                    snr[ch][w][i] = Noise0[ch][w][i] - NT[ch][w][i];
                    activeBands += nBand_s[i];
                }
            }
        }
    }

//-----------------
    startup_adjustNT (  );
//-----------------

//-------------------------------------------

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            vect_fpow34 ( xr[ch][w], x34[ch][w], nbmax3[ch] );
        }
    }

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            y = x34[ch][w];
            for ( i = 0; i < nsf[ch]; i++ )
            {
                n = nBand_s[i];
                vect_fmax2 ( y, n, x34max[ch][w] + i );
                gzero[ch][w][i] =
                    HX_MAX ( 0,
                          round_to_int ( ( gz_con1B *
                                           mbLogC ( x34max[ch][w][i] ) +
                                           gz_con2B ) ) );
                gmin[ch][w][i] = HX_MAX ( 0, gzero[ch][w][i] - GMIN_OFFSET );
                y += n;
            }
        }
    }

}

/*---------------------------------------------------------------*/
void
CBitAlloShort::startup_ms ( SIG_MASK sm[][3][12],
                            unsigned char signx[][3][192] )
{
    int i, n, ch, w;
    float *x, *y;
    unsigned char *s;
    float sxx[4];       // left, right, sum, diff
    int maskL, maskR;
    int cbwmb;
    int xNT, Nsum, Ndiff;
    int Noise0L, Noise0R;
    int NTR, NTL;
    int tsnr;

    activeBands = 0;

    for ( w = 0; w < 3; w++ )
    {
        x = xr[0][w];
        s = signx[0][w];
        for ( i = 0; i < nsf[0]; i++ )
        {
            n = nBand_s[i];
            fnc_sxx ( x, n, sxx );
            fnc_ms_process2 ( x, n, s );        //no sqrt(2) scale
            fnc_sxx ( x, n, sxx + 2 );
            xsxx[0][w][i] = sxx[0];
            xsxx[1][w][i] = sxx[1];

            cbwmb = look_log_cbwmb[i];
            Noise0L = mbLogB ( sxx[0] ) - cbwmb;
            if ( Noise0L < -2000 )
                NTL = 10000;
            else
            {
                maskL = ( mbLogB ( sm[0][w][i].mask ) - cbwmb );
                NTL = maskL - MNR + taperNT[i]; // noise target left

                // dropout prevention
                tsnr = Noise0L - NTL;
                if ( tsnr < 300 )
                {       // [-500,300] -> [0,300]
                    tsnr = 187 + ( ( 3 * tsnr ) >> 3 ) - tsnr;
                    NTL -= tsnr;
                }
                activeBands += n;
            }
            Noise0R = mbLogB ( sxx[1] ) - cbwmb;
            if ( Noise0R < -2000 )
                NTR = 10000;
            else
            {
                maskR = ( mbLogB ( sm[1][w][i].mask ) - cbwmb );
                NTR = maskR - MNR + taperNT[i]; // noise target right
                // dropout prevention
                tsnr = Noise0R - NTR;
                if ( tsnr < 300 )
                {       // [-500,300] -> [0,300]
                    tsnr = 187 + ( ( 3 * tsnr ) >> 3 ) - tsnr;
                    NTR -= tsnr;
                }

                activeBands += n;
            }

            Noise0[0][w][i] = Nsum = mbLogB ( sxx[2] ) - cbwmb;
            Noise0[1][w][i] = Ndiff = mbLogB ( sxx[3] ) - cbwmb;

            xNT = HX_MIN ( NTR, NTL ) + 300;       // 300 is scaleing for ms sqrt(2)
            NT[1][w][i] = NT[0][w][i] = xNT;
            if ( Ndiff < xNT )
            {
                NT[0][w][i] = LogSubber ( xNT, Ndiff );
                NT[0][w][i] -= 200;
            }
            if ( Nsum < xNT )
            {
                NT[1][w][i] = LogSubber ( xNT, Nsum );
                NT[1][w][i] -= 200;
            }

            snr[0][w][i] = Noise0[0][w][i] - NT[0][w][i];
            snr[1][w][i] = Noise0[1][w][i] - NT[1][w][i];

            x += n;
            s += n;
        }
    }

//-----------------
    startup_adjustNT (  );
//-----------------

    for ( w = 0; w < 3; w++ )
    {
        vect_fpow34 ( xr[0][w], x34[0][w], nbmax2[0] );
        vect_fpow34 ( xr[1][w], x34[1][w], nbmax2[1] );
    }

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            y = x34[ch][w];
            for ( i = 0; i < nsf[ch]; i++ )
            {
                n = nBand_s[i];
                vect_fmax2 ( y, n, x34max[ch][w] + i );
                gzero[ch][w][i] =
                    HX_MAX ( 0,
                          round_to_int ( ( gz_con1B *
                                           mbLogC ( x34max[ch][w][i] ) +
                                           gz_con2B ) ) );
                gmin[ch][w][i] = HX_MAX ( 0, gzero[ch][w][i] - GMIN_OFFSET );
                y += n;
            }
        }
    }

}

/*---------------------------------------------------------------*/
void
CBitAlloShort::startup_adjustNT (  )
{
    int i, w, ch, na, a;

//int ab, nab;

    na = 1;
    a = 0;

//nab = 1;
//ab = 0;

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            for ( i = 0; i < nsf[ch]; i++ )
            {
                if ( snr[ch][w][i] > 0 )
                {
                    a += NT[ch][w][i];
                    na++;
                    //ab += nBand_s[i]*NT[ch][w][i];
                    //nab+= nBand_s[i];
                }
            }
        }
    }

    a = a / na;
//ab = ab/nab;
    if ( a <= 500 )
        return;

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            for ( i = 0; i < nsf[ch]; i++ )
            {
                if ( snr[ch][w][i] > 0 )
                {
                    NT[ch][w][i] = ( NT[ch][w][i] + a ) >> 1;
                }
            }
        }
    }

}

/*---------------------------------------------------------------*/
void
CBitAlloShort::noise_seek_initial2 (  )
{
    int i, ch, w;
    float g4, d, g;

// 
// g4: gsf such that max quantized value = 4
// derived for aac g_offset = 100, mp3 g_offset = 8  adjust by -100+8
//

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            for ( i = 0; i < nsf[ch]; i++ )
            {
                g4 = gz_con1B * mbLogC ( x34max[ch][w][i] ) + ( 88.411238f - 100.0f + 8.0f );   // g4 w/g_offset
                d = ( 1.00f / 110.5f ) * ( 1800 - ( 2 * 8 ) * i -
                                           ( Noise0[ch][w][i] -
                                             NT[ch][w][i] ) );
                g = g4 + d;
                gsf[ch][w][i] = round_to_int ( g );
                gsf[ch][w][i] = HX_MIN ( gsf[ch][w][i], gzero[ch][w][i] );
                gsf[ch][w][i] = HX_MAX ( gsf[ch][w][i], gmin[ch][w][i] );
            }
        }
    }

}

/*===============================================================*/
int
CBitAlloShort::decrease_noise ( int s0, int n )
{
    int i;
    int s, smin;
    int tnoise, tnmin, thres;
    int niter;
    int absdn, absdnmin;

    s = s0 - 1;

    thres = NTarget;

    absdnmin = abs ( dn );
    tnmin = noise;
    smin = s0;
    niter = HX_MIN ( s, 20 );

    for ( i = 0; i < niter; i++ )
    {
        tnoise = ifnc_noise_actual ( y34, y, s, n, logn );
        absdn = abs ( tnoise - NTarget );
        if ( absdn < absdnmin )
        {
            absdnmin = absdn;
            tnmin = tnoise;
            smin = s;
        }
        if ( tnoise <= thres )
            break;
        s--;
    }

    noise = tnmin;

    return smin;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::increase_noise ( int s0, int n )
{
    int i;
    int s, smin;
    int tnoise, tnmin, thres;
    int absdn, absdnmin;

// dn < 0

    absdnmin = abs ( dn );

    s = s0;

    thres = NTarget;
    tnmin = noise;
    smin = s0;

    for ( i = 0; i < 20; i++ )
    {
        s++;
        tnoise = ifnc_noise_actual ( y34, y, s, n, logn );
        absdn = abs ( tnoise - NTarget );
        if ( absdn < absdnmin )
        {
            absdnmin = absdn;
            tnmin = tnoise;
            smin = s;
        }
        if ( tnoise >= thres )
            break;
    }

    noise = tnmin;

    return smin;
}

/*---------------------------------------------------------------*/
void
CBitAlloShort::noise_seek_actual (  )
{
    int i, ch, w;
    int s, n;

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            y34 = x34[ch][w];
            y = xr[ch][w];
            for ( i = 0; i < nsf[ch]; i++ )
            {
                NTarget = NT[ch][w][i];
                n = nBand_s[i];
                s = gsf[ch][w][i];
                if ( Noise0[ch][w][i] > NTarget )
                {
                    logn = look_log_cbwmb[i];
                    noise = ifnc_noise_actual ( y34, y, s, n, logn );
                    dn = noise - NTarget;
                    if ( dn > 100 )
                    {
                        s = decrease_noise ( s, n );
                    }
                    else if ( dn < -100 )
                    {
                        s = increase_noise ( s, n );
                    }
                    gsf[ch][w][i] = s;
                    Noise[ch][w][i] = noise;
                }
                else
                {
                    gsf[ch][w][i] = gzero[ch][w][i] + 5;
                    Noise[ch][w][i] = Noise0[ch][w][i];
                }

                y34 += n;
                y += n;
            }
        }
    }

}

/*===============================================================*/
void
CBitAlloShort::quant (  )
{
    int ch, i, n, w;
    float *x;
    int *qx;

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            x = x34[ch][w];
            qx = ix[ch][w];
            for ( i = 0; i < nsf[ch]; i++ )
            {
                n = nBand_s[i];
                ixmax[ch][w][i] = vect_quant ( x, qx, gsf[ch][w][i], n );
                x += n;
                qx += n;
            }
        }
    }

}

/*---------------------------------------------------------------*/
void
CBitAlloShort::quantB (  )
{
    int ch, i, n, w;
    float *x;
    int *qx;

// optimum quantizer

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            x = x34[ch][w];
            qx = ix[ch][w];
            for ( i = 0; i < nsf[ch]; i++ )
            {
                n = nBand_s[i];
                ixmax[ch][w][i] =
                    vect_quantB2 ( x, qx, gsf[ch][w][i], n, -.30f );
                //ixmax[ch][w][i] = vect_quantB(x, qx, gsf[ch][w][i], n);
                x += n;
                qx += n;
            }
        }
    }

}

/*===============================================================*/
int
CBitAlloShort::count_bits (  )
{
    int ch, bits;

    for ( bits = 0, ch = 0; ch < nchan; ch++ )
    {
        huff_bits[ch] = subdivide2 ( ixmax[ch], ix[ch], nsf[ch], ch );
        bits += huff_bits[ch];
    }
    return bits;
}

/*===============================================================*/
void
CBitAlloShort::fnc_sf_final ( int ch )
{
    int i, w;
    int scale_flag;
    int sp0;

// determine if sf scale required

    sp0 = 0;
    for ( i = 0; i < nsf[ch]; i++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            if ( active_sf[ch][w][i] )
            {
                sp0 |= ( sf_limit[0][i] - sf[ch][w][i] );
            }
        }
    }

    scale_flag = 1;     // assume scale flag needed (could be out of range also)
    if ( sp0 >= 0 )
    {
        scale_flag = 0;
    }

    scalefactor_scale[ch] = scale_flag;

}

/*----------------------------------------------------------------*/
void
CBitAlloShort::fnc_scale_factors01 (  )
{
    int i, ch, w;
    int Gtmp;
    int s, d, dN;

// routine used by V5T2 (tested by Neal) and V5T3

    for ( ch = 0; ch < nchan; ch++ )
    {
        scalefactor_scale[ch] = 0;
        for ( w = 0; w < 3; w++ )
        {
            /* compute G */
            Gtmp = -1;
            for ( i = 0; i < nsf[ch]; i++ )
            {
                if ( Noise0[ch][w][i] <= NT[ch][w][i] )
                {       // not active sf
                    active_sf[ch][w][i] = 0;
                    gsf[ch][w][i] = gzero[ch][w][i];
                }
                else
                {
                    active_sf[ch][w][i] = -1;   // -1 provision for branchless logic
                    gsf[ch][w][i] = HX_MAX ( gsf[ch][w][i], gmin[ch][w][i] );      // quant overflow protect
                    Gtmp = HX_MAX ( Gtmp, gsf[ch][w][i] );
                }
            }
            G[ch][w] = Gtmp;    // neg value will flag null w group
        }       // w loop

        GG[ch] = HX_MAX ( G[ch][0], G[ch][1] );
        GG[ch] = HX_MAX ( GG[ch], G[ch][2] );

        for ( w = 0; w < 3; w++ )
        {
            Gtmp = G[ch][w];
            if ( Gtmp < 0 )
            {   /* null w group for ch */
                subblock_gain[ch][w] = 0;
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    sf[ch][w][i] = 0;
                    gsf[ch][w][i] = gzero[ch][w][i];
                }
            }
            else
            {   /* not null w group */
                subblock_gain[ch][w] = ( GG[ch] - Gtmp ) & ( ~7 );
                subblock_gain[ch][w] = HX_MIN ( subblock_gain[ch][w], 7 * 8 );     // 3 bit code 
                Gtmp = GG[ch] - subblock_gain[ch][w];
                G[ch][w] = Gtmp;
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    sf[ch][w][i] = 0;
                    if ( active_sf[ch][w][i] )
                        sf[ch][w][i] = Gtmp - gsf[ch][w][i];
                }
            }
        }       // w loop

        /* choose scalefactor_scale  */
        fnc_sf_final ( ch );

        if ( scalefactor_scale[ch] == 0 )
        {
            for ( w = 0; w < 3; w++ )
            {
                if ( G[ch][w] < 0 )
                    continue;   // null group
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    //if( (i<6) && (Noise[ch][w][i] > NT[ch][w][i]) ) {
                    if ( ( Noise[ch][w][i] > NT[ch][w][i] ) )
                    {
                        sf[ch][w][i]++;
                    }
                    sf[ch][w][i] = HX_MIN ( G[ch][w], sf[ch][w][i] );      // prevent negative gsf
                    sf[ch][w][i] &= ( ~1 );

                }
            }
        }
        else
        {       //  scalefactor_scale[ch] == 1
            for ( w = 0; w < 3; w++ )
            {
                if ( G[ch][w] < 0 )
                    continue;   // null group
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    s = sf[ch][w][i] & ( ~3 );
                    d = sf[ch][w][i] - s;
                    dN = Noise[ch][w][i] - NT[ch][w][i] + 150 * d;
                    if ( ( dN > 250 ) )
                    {
                        s = s + 4;
                        s = HX_MIN ( G[ch][w], s ) & ( ~3 );       // prevent negative gsf
                    }
                    sf[ch][w][i] = s;
                }
            }
        }

        //apply hard limits
        //save limit pointers for possible limiting later
        psf_upper_limit[ch] = sf_upper_limit[scalefactor_scale[ch]];
        for ( w = 0; w < 3; w++ )
        {
            if ( G[ch][w] >= 0 )
            {   // not a null group
                vect_limits ( sf[ch][w], psf_upper_limit[ch], sf_lower_limit,   // this all 0 for short
                              nsf[ch] );
            }
        }

        /* back compute gsf */
        for ( w = 0; w < 3; w++ )
        {
            if ( G[ch][w] < 0 )
                continue;       // null w group, skip
            for ( i = 0; i < nsf[ch]; i++ )
            {
                if ( active_sf[ch][w][i] )
                {
                    gsf[ch][w][i] = G[ch][w] - sf[ch][w][i];
                    if ( gsf[ch][w][i] >= gzero[ch][w][i] )
                    {
                        gsf[ch][w][i] = gzero[ch][w][i];
                        sf[ch][w][i] = 0;
                    }
                }
            }
        }

    }   // end ch loop 

}

/*----------------------------------------------------------------*/
void
CBitAlloShort::fnc_scale_factors (  )
{
    int i, ch, w;
    int Gtmp;
    int s, d, dN;

// upgrade of v5t2 function

    for ( ch = 0; ch < nchan; ch++ )
    {
        scalefactor_scale[ch] = 0;
        for ( w = 0; w < 3; w++ )
        {
            /* compute G */
            Gtmp = -1;
            for ( i = 0; i < nsf[ch]; i++ )
            {
                gsf[ch][w][i] = HX_MAX ( gsf[ch][w][i], gmin[ch][w][i] );  // quant overflow protect
                active_sf[ch][w][i] = 0;
                if ( gsf[ch][w][i] < gzero[ch][w][i] )
                {
                    active_sf[ch][w][i] = -1;   // -1 provision for branchless
                    Gtmp = HX_MAX ( Gtmp, gsf[ch][w][i] );
                }
            }
            G[ch][w] = Gtmp;    // neg value will flag null w group
        }       // w loop

        GG[ch] = HX_MAX ( G[ch][0], G[ch][1] );
        GG[ch] = HX_MAX ( GG[ch], G[ch][2] );

        for ( w = 0; w < 3; w++ )
        {
            Gtmp = G[ch][w];
            if ( Gtmp < 0 )
            {   /* null w group for ch */
                subblock_gain[ch][w] = 0;
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    sf[ch][w][i] = 0;
                    gsf[ch][w][i] = gzero[ch][w][i];
                }
            }
            else
            {   /* not null w group */
                subblock_gain[ch][w] = ( GG[ch] - Gtmp ) & ( ~7 );
                subblock_gain[ch][w] = HX_MIN ( subblock_gain[ch][w], 7 * 8 );     // 3 bit code 
                Gtmp = GG[ch] - subblock_gain[ch][w];
                G[ch][w] = Gtmp;
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    sf[ch][w][i] = 0;
                    if ( active_sf[ch][w][i] )
                        sf[ch][w][i] = Gtmp - gsf[ch][w][i];
                }
            }
        }       // w loop

        /* choose scalefactor_scale  */
        fnc_sf_final ( ch );

        if ( scalefactor_scale[ch] == 0 )
        {
            for ( w = 0; w < 3; w++ )
            {
                if ( G[ch][w] < 0 )
                    continue;   // null group
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    if ( ( Noise[ch][w][i] > NT[ch][w][i] ) )
                    {
                        sf[ch][w][i]++;
                    }
                    sf[ch][w][i] = HX_MIN ( G[ch][w], sf[ch][w][i] );      // prevent negative gsf
                    sf[ch][w][i] &= ( ~1 );

                }
            }
        }
        else
        {       //  scalefactor_scale[ch] == 1
            for ( w = 0; w < 3; w++ )
            {
                if ( G[ch][w] < 0 )
                    continue;   // null group
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    s = sf[ch][w][i] & ( ~3 );
                    d = sf[ch][w][i] - s;
                    dN = Noise[ch][w][i] - NT[ch][w][i] + 150 * d;
                    if ( ( dN > 250 ) )
                    {
                        s = s + 4;
                        s = HX_MIN ( G[ch][w], s ) & ( ~3 );       // prevent negative gsf
                    }
                    sf[ch][w][i] = s;
                }
            }
        }

        //apply hard limits
        //save limit pointers for possible limiting later
        psf_upper_limit[ch] = sf_upper_limit[scalefactor_scale[ch]];
        for ( w = 0; w < 3; w++ )
        {
            if ( G[ch][w] >= 0 )
            {   // not a null group
                vect_limits ( sf[ch][w], psf_upper_limit[ch], sf_lower_limit,   // this all 0 for short
                              nsf[ch] );
            }
        }

        /* back compute gsf */
        for ( w = 0; w < 3; w++ )
        {
            if ( G[ch][w] < 0 )
                continue;       // null w group, skip
            for ( i = 0; i < nsf[ch]; i++ )
            {
                if ( active_sf[ch][w][i] )
                {
                    gsf[ch][w][i] = G[ch][w] - sf[ch][w][i];
                    if ( gsf[ch][w][i] >= gzero[ch][w][i] )
                    {
                        gsf[ch][w][i] = gzero[ch][w][i];
                        sf[ch][w][i] = 0;
                    }
                }
            }
        }

    }   // end ch loop 

}

/*===============================================================*/
int
CBitAlloShort::increase_bits ( int bits0 )
{
    int i, k, ch, w;
    int bits;

    for ( k = 0; k < 10; k++ )
    {
        for ( ch = 0; ch < nchan; ch++ )
        {
            for ( w = 0; w < 3; w++ )
            {
                for ( i = 0; i < nsf[ch]; i++ )
                    gsf[ch][w][i] = HX_MAX ( gsf[ch][w][i] - 1, 0 );
            }
        }
        fnc_scale_factors (  );
        quantB (  );
        bits = count_bits (  );
        if ( bits >= minTargetBits )
            break;
    }

    return bits;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::limit_bits ( int bits0 )
{
    int i, k, ch, w;
    int bits;

// used if decrease bits not able to bring into range

    for ( k = 0; k < 100; k++ )
    {
        for ( ch = 0; ch < nchan; ch++ )
        {
            for ( w = 0; w < 3; w++ )
            {
                for ( i = 0; i < nsf[ch]; i++ )
                    gsf[ch][w][i] = HX_MIN ( 127, gsf[ch][w][i] + 1 );
            }
        }
        fnc_scale_factors (  );
        quant (  );
        bits = count_bits (  );
        if ( bits <= maxBits )
            break;
    }

    return bits;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::limit_part23_bits (  )
{
    int i, k, ch, w;
    int bits;

    for ( k = 0; k < 100; k++ )
    {
        for ( ch = 0; ch < nchan; ch++ )
        {
            if ( huff_bits[ch] > PART23 )
            {
                for ( w = 0; w < 3; w++ )
                {
                    for ( i = 0; i < nsf[ch]; i++ )
                        gsf[ch][w][i] = HX_MIN ( 127, gsf[ch][w][i] + 1 );
                }
            }
        }
        fnc_scale_factors (  );
        quant (  );
        bits = count_bits (  );
        if ( ( huff_bits[0] <= PART23 ) && ( huff_bits[1] <= PART23 ) )
            break;
    }

    return bits;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::decrease_bits01 ( int bits0 )
{
    int i, k, ch, w;
    int bits;
    int thres;
    int deltaN;

    deltaN =
        round_to_int ( 75.0f *
                       ( 150.0f / ( 0.20f * ( activeBands + 10 ) ) ) );
    deltaN = HX_MIN ( deltaN, 200 );
    deltaN = HX_MAX ( deltaN, 40 );

    thres = maxTargetBits;

    deltaMNR = 0;

    for ( k = 0; k < 10; k++ )
    {
        deltaMNR += deltaN;
        for ( ch = 0; ch < nchan; ch++ )
        {
            for ( w = 0; w < 3; w++ )
            {
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    NT[ch][w][i] += deltaN;
                }
            }
        }
        noise_seek_actual (  );
        fnc_scale_factors (  );
        quant (  );
        bits = count_bits (  );
        if ( bits <= thres )
            break;
    }

    return bits;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::decrease_bits ( int bits0 )
{
    int i, k, ch, w;
    int bits;
    int deltaN;
    int f;

    f = ( 250 * 1024 ) / ( activeBands + 10 );
    deltaN = ( f * ( bits0 - maxTargetBits ) ) >> 10;
    deltaN = HX_MAX ( deltaN, 40 );

    deltaMNR = 0;

    for ( k = 0; k < 10; k++ )
    {
        deltaMNR += deltaN;
        for ( ch = 0; ch < nchan; ch++ )
        {
            for ( w = 0; w < 3; w++ )
            {
                for ( i = 0; i < nsf[ch]; i++ )
                {
                    NT[ch][w][i] += deltaN;
                }
            }
        }
        noise_seek_actual (  );
        fnc_scale_factors (  );
        quant (  );
        bits = count_bits (  );
        if ( bits <= maxTargetBits )
            break;
        deltaN = ( f * ( bits - maxTargetBits ) ) >> 10;
        deltaN = HX_MAX ( deltaN, 40 );
    }

    return bits;
}

/*===============================================================*/
void
CBitAlloShort::allocate (  )
{
    int ch;
    int bits;
    int bits0;

    if ( MNR < -200 )
    {
        minTargetBits = HX_MAX ( minTargetBits, ( 3 * TargetBits ) >> 2 );
    }

    noise_seek_initial2 (  );
    noise_seek_actual (  );
    fnc_scale_factors (  );
//quant();
    quantB (  );

    FeedbackBits = bits0 = bits = count_bits (  );

    if ( bits < minTargetBits )
    {
        bits = increase_bits ( bits );
        cnt9++;
    }

    if ( bits > maxTargetBits )
    {
        bits = decrease_bits ( bits );
        cnt7++;
    }

    if ( bits > maxBits )
    {
        bits = limit_bits ( bits );
        cnt8++;
    }

    if ( bits > PART23 )
    {
        for ( ch = 0; ch < nchan; ch++ )
        {
            if ( huff_bits[ch] > PART23 )
            {
                bits = limit_part23_bits (  );
                break;  // limit_part23 checks both channels
            }
        }
    }

    cnt3++;
    cnt4 += bits;
    cnt5 = cnt4 / cnt3;

}

/*====================================================================
 *
 * MPEG-1 mixed block allocation
 *
 * One granule/channel carries a 36 line long region (long sfbs 0..7,
 * normal type-0 window) followed by a 540 line short region (short
 * sfbs 3..11 in each of the three windows). Both regions share the
 * single global_gain of the granule; the short windows additionally
 * use their subblock_gain. Bit budgeting and the bit reservoir are
 * exactly the same machinery as the pure short allocator.
 *
 * The SIG_MASK array handed in uses one layout:
 *   entries 0..7          -> long scale factor bands 0..7
 *   entries 8..16         -> short scale factor bands 3..11
 *
 *====================================================================*/

typedef BI_L ( *MIX_COUNTSUB ) ( void *table, int ix[], int n );

static const int mix_sf_limit_long[2] = { 31, 62 };
static const int mix_sf_upper_long[2] = { 30, 60 };
static const int mix_sf_limit_short[2][12] = {
    { 31, 31, 31, 31, 31, 31, 15, 15, 15, 15, 15, 15 },
    { 62, 62, 62, 62, 62, 62, 30, 30, 30, 30, 30, 30 },
};
static const int mix_sf_upper_short[2][12] = {
    { 30, 30, 30, 30, 30, 30, 14, 14, 14, 14, 14, 14 },
    { 60, 60, 60, 60, 60, 60, 28, 28, 28, 28, 28, 28 },
};

static const MIX_COUNTSUB mix_subtable[6] = {
    ( MIX_COUNTSUB ) CountBits0,
    ( MIX_COUNTSUB ) CountBits1,
    ( MIX_COUNTSUB ) CountBits2,
    ( MIX_COUNTSUB ) CountBits3,
    ( MIX_COUNTSUB ) CountBits4,
    ( MIX_COUNTSUB ) CountBits5,
};

/*---------------------------------------------------------------*/
void
CBitAlloShort::mix_startup ( float xr_nat[][576], SIG_MASK sm[][36] )
{
    int ch, i, w, n;
    float *x;
    unsigned char *sg;
    int mask, mnr, tsnr, logn;

    mnr = MNR;
    activeBands = 0;
    mix_xr = xr_nat[0];

    for ( ch = 0; ch < nchan; ch++ )
        mixed_short_unpack ( xr_nat[ch], mix_view[ch] );

/* long region, natural lines 0..35, long sfbs 0..7 */
    for ( ch = 0; ch < nchan; ch++ )
    {
        int li_mag;
        x = xr_nat[ch];
        /* vect_fpow34's IEEE implementation only accepts non-negative
         * samples, so feed it the magnitude spectrum */
        for ( li_mag = 0; li_mag < 576; li_mag++ )
            mix_mag[ch][li_mag] = fabsf ( xr_nat[ch][li_mag] );
        vect_fpow34 ( mix_mag[ch], mix_x34l[ch], MIXED_LONG_LINES );
        for ( i = 0; i < mix_nsfl; i++ )
        {
            n = mix_nBand_l[i];
            logn = ( int ) ( 100.0f * dbLog ( ( float ) n ) );
            mix_Noise0_l[ch][i] =
                mbLogB ( vect_sign_sxx ( x, mix_signl[ch] + mix_start_l[i],
                                          n ) ) - logn;
            if ( mix_Noise0_l[ch][i] < -2000 )
            {
                mix_NT_l[ch][i] = mix_Noise0_l[ch][i] + 1000;
            }
            else
            {
                mask = mbLogB ( sm[ch][i].mask ) - logn;
                mix_NT_l[ch][i] = mask - mnr;
                tsnr = mix_Noise0_l[ch][i] - mix_NT_l[ch][i];
                if ( tsnr < 300 )
                {       /* dropout prevention, same rule as short path */
                    tsnr = 187 + ( ( 3 * tsnr ) >> 3 ) - tsnr;
                    mix_NT_l[ch][i] -= tsnr;
                }
                activeBands += n;
            }
            vect_fmax2 ( mix_x34l[ch] + mix_start_l[i], n,
                         mix_x34maxf_l[ch] + i );
            mix_gzero_l[ch][i] = HX_MAX ( 0,
                round_to_int ( gz_con1B * mbLogC ( mix_x34maxf_l[ch][i] )
                               + gz_con2B ) );
            mix_gmin_l[ch][i] = HX_MAX ( 0, mix_gzero_l[ch][i] - GMIN_OFFSET );
            x += n;
        }
    }

/* short region, compacted windows (short sfbs 3..11) */
    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            int jm;
            x = mix_view[ch][w];
            for ( jm = 0; jm < MIXED_SHORT_LINES; jm++ )
                mix_magview[ch][w][jm] = fabsf ( x[jm] );
            vect_fpow34 ( mix_magview[ch][w], x34[ch][w],
                          MIXED_SHORT_LINES );
            sg = signx[ch][w];
            for ( i = MIXED_SHORT_SFB_LO;
                  i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
            {
                n = nBand_s[i];
                logn = ( int ) ( 100.0f * dbLog ( ( float ) n ) );
                xsxx[ch][w][i] =
                    vect_sign_sxx ( x + startBand_s[i], sg + startBand_s[i],
                                    n );
                Noise0[ch][w][i] = mbLogB ( xsxx[ch][w][i] ) - logn;
                if ( Noise0[ch][w][i] < -2000 )
                {
                    NT[ch][w][i] = Noise0[ch][w][i] + 1000;
                    snr[ch][w][i] = -1000;
                }
                else
                {
                    mask = mbLogB ( sm[ch][8 + ( i - MIXED_SHORT_SFB_LO)].mask )
                        - logn;
                    NT[ch][w][i] = mask - mnr;
                    tsnr = Noise0[ch][w][i] - NT[ch][w][i];
                    if ( tsnr < 300 )
                    {
                        tsnr = 187 + ( ( 3 * tsnr ) >> 3 ) - tsnr;
                        NT[ch][w][i] -= tsnr;
                    }
                    snr[ch][w][i] = Noise0[ch][w][i] - NT[ch][w][i];
                    activeBands += n;
                }
                vect_fmax2 ( x + startBand_s[i], n, x34max[ch][w] + i );
                gzero[ch][w][i] = HX_MAX ( 0,
                    round_to_int ( gz_con1B * mbLogC ( x34max[ch][w][i] )
                                   + gz_con2B ) );
                gmin[ch][w][i] = HX_MAX ( 0, gzero[ch][w][i] - GMIN_OFFSET );
            }
        }
    }
}

/*---------------------------------------------------------------*/
void
CBitAlloShort::mix_noise_seek (  )
{
    int ch, i, w, s, n, logn;

    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( i = 0; i < mix_nsfl; i++ )
        {
            n = mix_nBand_l[i];
            logn = ( int ) ( 100.0f * dbLog ( ( float ) n ) );
            s = round_to_int ( gz_con1B * mbLogC ( mix_x34maxf_l[ch][i] )
                               + ( 88.411238f - 100.0f + 8.0f ) );
            s = HX_MIN ( s, mix_gzero_l[ch][i] );
            s = HX_MAX ( s, mix_gmin_l[ch][i] );
            mix_gsfl[ch][i] = s;
            if ( mix_Noise0_l[ch][i] <= mix_NT_l[ch][i] )
            {
                mix_gsfl[ch][i] = mix_gzero_l[ch][i] + 5;
            }

            else
            {
                int dn0, dn;
                dn = ifnc_noise_actual ( mix_x34l[ch] + mix_start_l[i],
                                         mix_xr + ch * 576 + mix_start_l[i],
                                         s, n, logn );
                dn0 = mix_NT_l[ch][i];
                if ( dn > dn0 + 100 )
                {
                    int k, smin = s, dnmin = abs ( dn - dn0 );
                    for ( k = 0; k < 20 && s > 0; k++ )
                    {
                        s--;
                        dn = ifnc_noise_actual (
                            mix_x34l[ch] + mix_start_l[i],
                            mix_xr + ch * 576 + mix_start_l[i], s, n, logn );
                        if ( abs ( dn - dn0 ) < dnmin )
                        {
                            dnmin = abs ( dn - dn0 );
                            smin = s;
                        }
                        if ( dn <= dn0 )
                            break;
                    }
                    mix_gsfl[ch][i] = smin;
                }
                else if ( dn < dn0 - 100 )
                {
                    int k, smin = s, dnmin = abs ( dn - dn0 );
                    for ( k = 0; k < 20; k++ )
                    {
                        s++;
                        dn = ifnc_noise_actual (
                            mix_x34l[ch] + mix_start_l[i],
                            mix_xr + ch * 576 + mix_start_l[i], s, n, logn );
                        if ( abs ( dn - dn0 ) < dnmin )
                        {
                            dnmin = abs ( dn - dn0 );
                            smin = s;
                        }
                        if ( dn >= dn0 )
                            break;
                    }
                    mix_gsfl[ch][i] = smin;
                }
            }
        }

        for ( w = 0; w < 3; w++ )
        {
            for ( i = MIXED_SHORT_SFB_LO;
                  i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
            {
                n = nBand_s[i];
                logn = look_log_cbwmb[i];
                s = round_to_int ( gz_con1B * mbLogC ( x34max[ch][w][i] )
                                   + ( 88.411238f - 100.0f + 8.0f ) );
                s = HX_MIN ( s, gzero[ch][w][i] );
                s = HX_MAX ( s, gmin[ch][w][i] );
                gsf[ch][w][i] = s;
                if ( Noise0[ch][w][i] <= NT[ch][w][i] )
                {
                    gsf[ch][w][i] = gzero[ch][w][i] + 5;
                }
                else
                {
                    int dn0, dn;
                    dn = ifnc_noise_actual (
                        x34[ch][w] + startBand_s[i],
                        mix_view[ch][w] + startBand_s[i], s, n, logn );
                    dn0 = NT[ch][w][i];
                    if ( dn > dn0 + 100 )
                    {
                        int k, smin = s, dnmin = abs ( dn - dn0 );
                        for ( k = 0; k < 20 && s > 0; k++ )
                        {
                            s--;
                            dn = ifnc_noise_actual (
                                x34[ch][w] + startBand_s[i],
                                mix_view[ch][w] + startBand_s[i], s, n,
                                logn );
                            if ( abs ( dn - dn0 ) < dnmin )
                            {
                                dnmin = abs ( dn - dn0 );
                                smin = s;
                            }
                            if ( dn <= dn0 )
                                break;
                        }
                        gsf[ch][w][i] = smin;
                    }
                    else if ( dn < dn0 - 100 )
                    {
                        int k, smin = s, dnmin = abs ( dn - dn0 );
                        for ( k = 0; k < 20; k++ )
                        {
                            s++;
                            dn = ifnc_noise_actual (
                                x34[ch][w] + startBand_s[i],
                                mix_view[ch][w] + startBand_s[i], s, n,
                                logn );
                            if ( abs ( dn - dn0 ) < dnmin )
                            {
                                dnmin = abs ( dn - dn0 );
                                smin = s;
                            }
                            if ( dn >= dn0 )
                                break;
                        }
                        gsf[ch][w][i] = smin;
                    }
                }
            }
        }
    }
}

/*---------------------------------------------------------------*/
void
CBitAlloShort::mix_scale_factors (  )
{
    int ch, i, w;
    int Gtmp, sp0, scale_flag;

    for ( ch = 0; ch < nchan; ch++ )
    {
        scalefactor_scale[ch] = 0;

    /* window gains for the short region */
        for ( w = 0; w < 3; w++ )
        {
            Gtmp = -1;
            for ( i = MIXED_SHORT_SFB_LO;
                  i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
            {
                gsf[ch][w][i] = HX_MAX ( gsf[ch][w][i], gmin[ch][w][i] );
                mix_active_s[ch][w][i] = 0;
                if ( gsf[ch][w][i] < gzero[ch][w][i] )
                {
                    mix_active_s[ch][w][i] = -1;
                    Gtmp = HX_MAX ( Gtmp, gsf[ch][w][i] );
                }
            }
            G[ch][w] = Gtmp;
        }
        GG[ch] = HX_MAX ( G[ch][0], G[ch][1] );
        GG[ch] = HX_MAX ( GG[ch], G[ch][2] );

    /* long region shares GG, no subblock gain */
        for ( i = 0; i < mix_nsfl; i++ )
        {
            mix_gsfl[ch][i] = HX_MAX ( mix_gsfl[ch][i], mix_gmin_l[ch][i] );
            mix_active_l[ch][i] = 0;
            if ( mix_gsfl[ch][i] < mix_gzero_l[ch][i] )
            {
                mix_active_l[ch][i] = -1;
                GG[ch] = HX_MAX ( GG[ch], mix_gsfl[ch][i] );
            }
        }

    /* long scale factors against the shared global gain */
        for ( i = 0; i < mix_nsfl; i++ )
        {
            mix_sfl[ch][i] = 0;
            if ( mix_active_l[ch][i] )
                mix_sfl[ch][i] = GG[ch] - mix_gsfl[ch][i];
            if ( mix_sfl[ch][i] < 0 )
                mix_sfl[ch][i] = 0;
        }

        for ( w = 0; w < 3; w++ )
        {
            Gtmp = G[ch][w];
            if ( Gtmp < 0 )
            {
                subblock_gain[ch][w] = 0;

                for ( i = MIXED_SHORT_SFB_LO;
                      i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
                {
                    sf[ch][w][i] = 0;
                    gsf[ch][w][i] = gzero[ch][w][i];
                }
            }
            else
            {
                int gg_emit, sg_emit, sg_raw_max;
                subblock_gain[ch][w] = ( GG[ch] - Gtmp ) & ( ~7 );
                subblock_gain[ch][w] = HX_MIN ( subblock_gain[ch][w], 7 * 8 );
                /* the dequantization exponent of a short sample is
                 * global_gain - 8*subblock_gain - 2*sf, so the
                 * transmitted global gain must cover eight times the
                 * transmitted subblock gain. Clamp in the emitted
                 * (offset) domain to keep every exponent non-negative. */
                gg_emit = HX_MIN ( 255, GG[ch] + ( 4 * 32 + 14 ) );
                sg_emit = subblock_gain[ch][w] >> 3;
                if ( 8 * sg_emit > gg_emit )
                {
                    sg_emit = gg_emit / 8;
                    subblock_gain[ch][w] = sg_emit << 3;
                }

                Gtmp = GG[ch] - subblock_gain[ch][w];
                G[ch][w] = Gtmp;
                for ( i = MIXED_SHORT_SFB_LO;
                      i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
                {
                    sf[ch][w][i] = 0;
                    if ( mix_active_s[ch][w][i] )
                        sf[ch][w][i] = Gtmp - gsf[ch][w][i];
                }
            }
        }

    /* scale factor scale: long and short limits share one flag.
     * Working gains are kept in the 2x MP3 scale factor unit, matching
     * the pure short allocator, so the emitted value is shifted once
     * (scale 0) or twice (scale 1) in mix_output(). */
        sp0 = 0;
        for ( i = 0; i < mix_nsfl; i++ )
            if ( mix_active_l[ch][i] )
                sp0 |= ( mix_sf_limit_long[0] - mix_sfl[ch][i] );
        for ( w = 0; w < 3; w++ )
            for ( i = MIXED_SHORT_SFB_LO;
                  i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
                if ( mix_active_s[ch][w][i] )
                    sp0 |= ( mix_sf_limit_short[0][i] - sf[ch][w][i] );
        scale_flag = 1;
        if ( sp0 >= 0 )
            scale_flag = 0;
        scalefactor_scale[ch] = scale_flag;

        for ( i = 0; i < mix_nsfl; i++ )
        {
            if ( mix_sfl[ch][i] > mix_sf_upper_long[scale_flag] )
                mix_sfl[ch][i] = mix_sf_upper_long[scale_flag];
        }

    /* short scale factors, hard limits and back computed gsf */
        for ( w = 0; w < 3; w++ )
        {
            if ( G[ch][w] < 0 )
                continue;
            for ( i = MIXED_SHORT_SFB_LO;
                  i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
            {
                sf[ch][w][i] = HX_MIN ( sf[ch][w][i],
                                        mix_sf_limit_short[scale_flag][i] );
                if ( sf[ch][w][i] > mix_sf_upper_short[scale_flag][i] )
                    sf[ch][w][i] = mix_sf_upper_short[scale_flag][i];
                if ( sf[ch][w][i] < 0 )
                    sf[ch][w][i] = 0;
                if ( mix_active_s[ch][w][i] )
                {
                    gsf[ch][w][i] = G[ch][w] - sf[ch][w][i];
                    if ( gsf[ch][w][i] >= gzero[ch][w][i] )
                    {
                        gsf[ch][w][i] = gzero[ch][w][i];
                        sf[ch][w][i] = 0;
                    }
                }
            }
        }
    }
}

/*---------------------------------------------------------------*/
void
CBitAlloShort::mix_quant (  )
{
    int ch, i, w, n, k;

/* the mixed huffman path only emits no-linbit tables, whose largest
 * representable magnitude is 15; clip every quantized coefficient. */
    for ( ch = 0; ch < nchan; ch++ )
    {
        for ( i = 0; i < mix_nsfl; i++ )
        {
            n = mix_nBand_l[i];
            mix_ixmaxl[ch][i] =
                vect_quantB2 ( mix_x34l[ch] + mix_start_l[i],
                               mix_ixl[ch] + mix_start_l[i],
                               mix_gsfl[ch][i], n, -.30f );
            for ( k = 0; k < n; k++ )
                if ( mix_ixl[ch][mix_start_l[i] + k] > 15 )
                    mix_ixl[ch][mix_start_l[i] + k] = 15;
            mix_ixmaxl[ch][i] = HX_MIN ( mix_ixmaxl[ch][i], 15 );
        }
        for ( w = 0; w < 3; w++ )
        {
            for ( i = MIXED_SHORT_SFB_LO;
                  i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
            {
                n = nBand_s[i];
                ixmax[ch][w][i] =
                    vect_quantB2 ( x34[ch][w] + startBand_s[i],
                                   ix[ch][w] + startBand_s[i],
                                   gsf[ch][w][i], n, -.30f );
                for ( k = 0; k < n; k++ )
                    if ( ix[ch][w][startBand_s[i] + k] > 15 )
                        ix[ch][w][startBand_s[i] + k] = 15;
                ixmax[ch][w][i] = HX_MIN ( ixmax[ch][w][i], 15 );
            }
        }
    }
}

/*---------------------------------------------------------------*/
/* choose a huffman table for a big-value region, using the same
 * maximum-value ladder as the long block allocator. The CountBits
 * functions return a secondary index (0 or 1) selecting between two
 * equivalent tables for the range. */
static void
mix_pick_table ( int ixmax, int secondary, int *table_out, int *icase_out,
                 void **table_ptr )
{
    int ixm = ixmax;
    /* The mixed allocator only uses the no-linbit huffman tables
     * (0..15); their counting and packing code paths are identical and
     * always bit exact. Coefficients above 15 are rare at the supported
     * bit rate and the quantizer already clips at 31. */
    ixm = HX_MIN ( ixm, 15 );
    if ( ixm <= 22 )
    {
        *icase_out = CountCase[ixm].icase;
        *table_ptr = CountCase[ixm].table;
        *table_out = SelectTable[ixm][secondary];
        return;
    }
    if ( ixm <= 30 )
    {
        *icase_out = CountCase[23].icase;
        *table_ptr = CountCase[23].table;
        *table_out = secondary ? 24 : 19;
    }
    else if ( ixm <= 46 )
    {
        *icase_out = CountCase[24].icase;
        *table_ptr = CountCase[24].table;
        *table_out = secondary ? 20 : 25;
    }
    else if ( ixm <= 78 )
    {
        *icase_out = CountCase[25].icase;
        *table_ptr = CountCase[25].table;
        *table_out = secondary ? 26 : 20;
    }
    else if ( ixm <= 142 )
    {
        *icase_out = CountCase[26].icase;
        *table_ptr = CountCase[26].table;
        *table_out = secondary ? 21 : 27;
    }
    else if ( ixm <= 270 )
    {
        *icase_out = CountCase[27].icase;
        *table_ptr = CountCase[27].table;
        *table_out = secondary ? 28 : 21;
    }
    else if ( ixm <= 526 )
    {
        *icase_out = CountCase[28].icase;
        *table_ptr = CountCase[28].table;
        *table_out = secondary ? 22 : 29;
    }
    else if ( ixm <= 1038 )
    {
        *icase_out = CountCase[29].icase;
        *table_ptr = CountCase[29].table;
        *table_out = secondary ? 30 : 22;
    }
    else if ( ixm <= 2062 )
    {
        *icase_out = CountCase[30].icase;
        *table_ptr = CountCase[30].table;
        *table_out = secondary ? 23 : 30;
    }
    else
    {
        *icase_out = CountCase[31].icase;
        *table_ptr = CountCase[31].table;
        *table_out = secondary ? 23 : 31;
    }
    ( void ) ixm;
}

/*---------------------------------------------------------------*/
/* build the transmission order 576 line quantized spectrum */
void
CBitAlloShort::mix_build_tx ( int ch, int tx[576], unsigned char txs[576] )
{
    int i, w, s, k, pos;

    for ( i = 0; i < MIXED_LONG_LINES; i++ )
    {
        tx[i] = mix_ixl[ch][i];
        txs[i] = mix_signl[ch][i];
    }
    pos = MIXED_LONG_LINES;
    for ( s = MIXED_SHORT_SFB_LO; s < MIXED_SHORT_SFB_HI; s++ )
    {
        for ( w = 0; w < 3; w++ )
        {
            for ( k = startBand_s[s]; k < startBand_s[s + 1]; k++ )
            {
                tx[pos] = ix[ch][w][k];
                txs[pos] = signx[ch][w][k];
                pos++;
            }
        }
    }
    for ( ; pos < 576; pos++ )
    {
        tx[pos] = 0;
        txs[pos] = 0;
    }
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::mix_subdivide ( int ch )
{
    int i, w, s;
    int big_end_sfb, quad_end_sfb, nbig_total, nbig0;
    int rmax0, rmax1;
    BI_L bi;
    int bits = 0;
    static int tx[2][576];
    static unsigned char txs[2][576];

    mix_build_tx ( ch, tx[ch], txs[ch] );

/* find end of big and count1 regions among short sfbs (3..11) */
    quad_end_sfb = MIXED_SHORT_SFB_LO - 1;
    big_end_sfb = MIXED_SHORT_SFB_LO - 1;
    for ( s = MIXED_SHORT_SFB_HI - 1; s >= MIXED_SHORT_SFB_LO; s-- )
    {
        for ( w = 0; w < 3; w++ )
        {
            if ( ixmax[ch][w][s] > 0 && quad_end_sfb < s )
                quad_end_sfb = s;
            if ( ixmax[ch][w][s] > 1 && big_end_sfb < s )
                big_end_sfb = s;
        }
    }
/* long region: any band with values beyond one */
    {
        int long_big = 0, long_any = 0;
        for ( i = 0; i < mix_nsfl; i++ )
        {
            if ( mix_ixmaxl[ch][i] > 0 )
                long_any = 1;
            if ( mix_ixmaxl[ch][i] > 1 )
                long_big = 1;
        }
        if ( !long_any && quad_end_sfb < MIXED_SHORT_SFB_LO )
        {
            mix_save[ch].bits = 0;
            return 0;
        }
        ( void ) long_big;
    }

/* region 0 is fixed by the MP3 spec for mixed blocks at the long/short
 * boundary: it covers the 36 long lines (18 value pairs). The decoder
 * always uses scale factor band 8 here and ignores region0_count.
 * Region 1 covers the big values of every transmitted short sfb. */
    nbig0 = MIXED_LONG_LINES;
    nbig_total = nbig0;
    for ( s = MIXED_SHORT_SFB_LO; s <= big_end_sfb; s++ )
        nbig_total += 3 * nBand_s[s];

/* region maxima */
    rmax0 = 0;
    for ( i = 0; i < mix_nsfl; i++ )
        rmax0 = HX_MAX ( rmax0, mix_ixmaxl[ch][i] );
    rmax1 = 0;
    for ( s = MIXED_SHORT_SFB_LO; s <= big_end_sfb; s++ )
        for ( w = 0; w < 3; w++ )
            rmax1 = HX_MAX ( rmax1, ixmax[ch][w][s] );

/* pick huffman tables with the same fixed tables as the long path */
    mix_save[ch].ntable_out[0] = mix_save[ch].ntable_out[1] = 0;
    mix_save[ch].ntable_out[2] = 0;
    if ( rmax0 > 0 )
    {
        void *tptr;
        int icase;
        int rm0 = HX_MIN ( rmax0, 15 );
        bi = mix_subtable[CountCase[rm0].icase] (
            CountCase[rm0].table, tx[ch], nbig0 );
        bits += bi.bits;
        mix_pick_table ( rmax0, bi.index,
                         &mix_save[ch].ntable_out[0], &icase, &tptr );
    }
    if ( rmax1 > 0 )
    {
        void *tptr;
        int icase;
        int rm1 = HX_MIN ( rmax1, 15 );
        bi = mix_subtable[CountCase[rm1].icase] (
            CountCase[rm1].table,
            tx[ch] + nbig0, nbig_total - nbig0 );
        bits += bi.bits;
        mix_pick_table ( rmax1, bi.index,
                         &mix_save[ch].ntable_out[1], &icase, &tptr );
    }

/* count1 region: only the short sfbs after the big region, in the
 * same sfb/window transmission order, padded to whole quads. Bands
 * beyond quad_end_sfb are zero and simply not transmitted, exactly
 * like the pure short allocator. */
    {
        int k = 0, nquads;
        int pos = nbig_total;
        for ( s = big_end_sfb + 1; s <= quad_end_sfb; s++ )
        {
            int width = 3 * nBand_s[s];
            for ( i = 0; i < width; i++ )
                ix_reorder_mix[k++] = tx[ch][pos + i];
            pos += width;
        }
        ix_reorder_mix[k] = ix_reorder_mix[k + 1]
            = ix_reorder_mix[k + 2] = 0;
        k = ( k + 3 ) & ( ~3 );
        nquads = k >> 2;
        bi = CountBitsQuad ( ix_reorder_mix, nquads );
        bits += bi.bits;
        mix_save[ch].ntable_out[3] = bi.index;
        mix_save[ch].nquads = nquads;
    }

    mix_save[ch].cbreg[0] = 0;
    mix_save[ch].cbreg[1] = big_end_sfb;
    mix_save[ch].cbreg[2] = quad_end_sfb;
    mix_save[ch].nbig = nbig_total;
    mix_save[ch].bits = bits;

    return bits;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::mix_count_bits (  )
{
    int ch, bits;
    for ( bits = 0, ch = 0; ch < nchan; ch++ )
    {
        huff_bits[ch] = mix_subdivide ( ch );
        bits += huff_bits[ch];
    }
    return bits;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::mix_increase_bits ( int bits0 )
{
    int k, ch, i, w, bits = bits0;
    for ( k = 0; k < 10; k++ )
    {
        for ( ch = 0; ch < nchan; ch++ )
        {
            for ( i = 0; i < mix_nsfl; i++ )
                mix_gsfl[ch][i] = HX_MAX ( mix_gsfl[ch][i] - 1, 0 );
            for ( w = 0; w < 3; w++ )
                for ( i = MIXED_SHORT_SFB_LO;
                      i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
                    gsf[ch][w][i] = HX_MAX ( gsf[ch][w][i] - 1, 0 );
        }
        mix_scale_factors (  );
        mix_quant (  );
        bits = mix_count_bits (  );
        if ( bits >= minTargetBits )
            break;
    }
    return bits;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::mix_decrease_bits ( int bits0 )
{
    int k, ch, i, w, bits = bits0;
    int deltaN;
    deltaN = HX_MAX ( ( 250 * 1024 ) / ( activeBands + 10 ), 40 );
    for ( k = 0; k < 10; k++ )
    {
        for ( ch = 0; ch < nchan; ch++ )
        {
            for ( i = 0; i < mix_nsfl; i++ )
                mix_NT_l[ch][i] += deltaN;
            for ( w = 0; w < 3; w++ )
                for ( i = MIXED_SHORT_SFB_LO;
                      i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
                    NT[ch][w][i] += deltaN;
        }
        mix_noise_seek (  );
        mix_scale_factors (  );
        mix_quant (  );
        bits = mix_count_bits (  );
        if ( bits <= maxTargetBits )
            break;
    }
    return bits;
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::mix_limit_bits ( int bits0 )
{
    int k, ch, i, w, bits = bits0;
    for ( k = 0; k < 100; k++ )
    {
        for ( ch = 0; ch < nchan; ch++ )
        {
            for ( i = 0; i < mix_nsfl; i++ )
                mix_gsfl[ch][i] = HX_MIN ( 127, mix_gsfl[ch][i] + 1 );
            for ( w = 0; w < 3; w++ )
                for ( i = MIXED_SHORT_SFB_LO;
                      i < mix_nsfs + MIXED_SHORT_SFB_LO; i++ )
                    gsf[ch][w][i] = HX_MIN ( 127, gsf[ch][w][i] + 1 );
        }
        mix_scale_factors (  );
        mix_quant (  );
        bits = mix_count_bits (  );
        if ( bits <= maxBits )
            break;
    }
    return bits;
}

/*---------------------------------------------------------------*/
void
CBitAlloShort::mix_output ( SCALEFACT sf_out[], GR gr_data[],
                            int ix_arg[][576], unsigned char signx_arg[][576] )
{
    int ch, i, w, s;

    for ( ch = 0; ch < nchan; ch++ )
    {
        if ( mix_save[ch].bits <= 0 )
        {

            gr_data[ch].global_gain = 0;
            gr_data[ch].window_switching_flag = 1;
            gr_data[ch].block_type = 2;
            gr_data[ch].mixed_block_flag = 1;
            gr_data[ch].preflag = 0;
            gr_data[ch].scalefac_scale = 0;
            gr_data[ch].table_select[0] = 0;
            gr_data[ch].table_select[1] = 0;
            gr_data[ch].table_select[2] = 0;
            gr_data[ch].subblock_gain[0] = 0;
            gr_data[ch].subblock_gain[1] = 0;
            gr_data[ch].subblock_gain[2] = 0;
            gr_data[ch].big_values = 0;
            gr_data[ch].region0_count = 0;
            gr_data[ch].region1_count = 0;
            gr_data[ch].count1table_select = 0;
            gr_data[ch].aux_nreg[0] = 0;
            gr_data[ch].aux_nreg[1] = 0;
            gr_data[ch].aux_nreg[2] = 0;
            gr_data[ch].aux_nquads = 0;
            gr_data[ch].aux_bits = 0;
            gr_data[ch].aux_not_null = 0;
            for ( i = 0; i < 21; i++ )
                sf_out[ch].l[i] = 0;
            for ( w = 0; w < 3; w++ )
                for ( i = 0; i < 12; i++ )
                    sf_out[ch].s[w][i] = 0;
            continue;
        }

        gr_data[ch].global_gain = GG[ch] + ( 4 * 32 + 14 );
        if ( gr_data[ch].global_gain > 255 )
            gr_data[ch].global_gain = 255;

        gr_data[ch].window_switching_flag = 1;
        gr_data[ch].block_type = 2;
        gr_data[ch].mixed_block_flag = 1;
        gr_data[ch].preflag = 0;
        gr_data[ch].scalefac_scale = scalefactor_scale[ch];
        gr_data[ch].table_select[0] = mix_save[ch].ntable_out[0];
        gr_data[ch].table_select[1] = mix_save[ch].ntable_out[1];
        gr_data[ch].table_select[2] = 0;

    /* final hard guarantee: 8*subblock_gain must not exceed the emitted
     * global gain, otherwise every short sample of that window has a
     * negative dequantization exponent and decoders reject the frame. */
        {
            int ww;
            for ( ww = 0; ww < 3; ww++ )
            {
                int sg = subblock_gain[ch][ww] >> 3;
                if ( 8 * sg > gr_data[ch].global_gain )
                    sg = gr_data[ch].global_gain / 8;
                gr_data[ch].subblock_gain[ww] = sg;
            }
            if ( gr_data[ch].global_gain < 48 )
                fprintf ( stderr, "[clamp-run] ch%d gg=%d -> sg=%d,%d,%d\n",
                          ch, gr_data[ch].global_gain,
                          gr_data[ch].subblock_gain[0],
                          gr_data[ch].subblock_gain[1],
                          gr_data[ch].subblock_gain[2] );
        }
        gr_data[ch].count1table_select = mix_save[ch].ntable_out[3];
        gr_data[ch].region0_count = 0;
        gr_data[ch].region1_count = 0;
        gr_data[ch].big_values = mix_save[ch].nbig / 2;
        /* region 0 = the 36 long lines (18 pairs), region 1 = the
         * big values of all transmitted short scale factor bands */
        gr_data[ch].aux_nreg[0] = MIXED_LONG_LINES / 2;
        gr_data[ch].aux_nreg[1] =
            ( mix_save[ch].nbig / 2 ) - gr_data[ch].aux_nreg[0];
        gr_data[ch].aux_nreg[2] = 0;
        gr_data[ch].aux_nquads = mix_save[ch].nquads;
        gr_data[ch].aux_bits = huff_bits[ch];
        gr_data[ch].aux_not_null = huff_bits[ch];

    /* scale factors: long 0..7, short 3..11, everything else zero.
     * The working gains are kept in the unshifted domain; the values
     * written to the bitstream are shifted by scalefactor_scale,
     * exactly as the pure short allocator does in output_sf(). */
        for ( i = 0; i < 23; i++ )
            sf_out[ch].l[i] = 0;
        for ( w = 0; w < 3; w++ )
            for ( i = 0; i < 13; i++ )
                sf_out[ch].s[w][i] = 0;
        if ( scalefactor_scale[ch] == 0 )
        {
            for ( i = 0; i < mix_nsfl; i++ )
                sf_out[ch].l[i] = mix_sfl[ch][i] >> 1;
            for ( w = 0; w < 3; w++ )
                for ( s = MIXED_SHORT_SFB_LO; s < MIXED_SHORT_SFB_HI; s++ )
                    sf_out[ch].s[w][s] = sf[ch][w][s] >> 1;
        }
        else
        {
            for ( i = 0; i < mix_nsfl; i++ )
                sf_out[ch].l[i] = mix_sfl[ch][i] >> 2;
            for ( w = 0; w < 3; w++ )
                for ( s = MIXED_SHORT_SFB_LO; s < MIXED_SHORT_SFB_HI; s++ )
                    sf_out[ch].s[w][s] = sf[ch][w][s] >> 2;
        }

    /* guarantee every MP3 dequantization exponent is non-negative.
     * Long samples use global_gain - 2*(1+scs)*sf; short samples use
     * global_gain - 8*subblock_gain - 2*(1+scs)*sf. Clamp offending
     * scale factors to the largest value that still satisfies this. */
        {
            int scs = gr_data[ch].scalefac_scale;
            int sfmult = 2 * ( 1 + scs );
            int gg = gr_data[ch].global_gain;
            int max_long_sf = sfmult ? gg / sfmult : 0;
            for ( i = 0; i < mix_nsfl; i++ )
                if ( sf_out[ch].l[i] > max_long_sf )
                    sf_out[ch].l[i] = max_long_sf;
            for ( w = 0; w < 3; w++ )
            {
                int avail = gg - 8 * gr_data[ch].subblock_gain[w];
                int max_short_sf = ( avail > 0 && sfmult )
                    ? avail / sfmult : 0;
                for ( s = MIXED_SHORT_SFB_LO; s < MIXED_SHORT_SFB_HI; s++ )
                    if ( sf_out[ch].s[w][s] > max_short_sf )
                        sf_out[ch].s[w][s] = max_short_sf;
            }
        }

    /* transmission order quantized spectrum and signs */
        mix_build_tx ( ch, ix_arg[ch], signx_arg[ch] );

    }
}

/*---------------------------------------------------------------*/
int
CBitAlloShort::BitAlloMixed ( float xr_nat[][576], SIG_MASK sm[][36],
                              int nchan_arg,
                              int min_bits_arg, int target_bits_arg,
                              int max_bits_arg, int bit_pool_arg,
                              SCALEFACT sf_out[], GR gr_data[],
                              int ix_arg[][576],
                              unsigned char signx_arg[][576], int MNR_arg )
{
    int bits;

    MNR = MNR_arg;
    if ( h_id == 0 )
        MNR = HX_MIN ( MNR, 850 );

    call_count++;
    nchan = nchan_arg;
    ms_flag = 0;

    maxBits = HX_MIN ( 4000 * nchan, max_bits_arg );
    minTargetBits = min_bits_arg;
    if ( minTargetBits < 0 )
        minTargetBits = 0;
    TargetBits = target_bits_arg;
    PoolBits = bit_pool_arg;

    maxTargetBits = TargetBits + ( ( 614 * PoolBits ) >> 10 );
    maxTargetBits = ( maxBits + maxTargetBits ) >> 1;
    maxTargetBits = HX_MIN ( maxBits, maxTargetBits );

/* band geometry, 44.1 kHz tables */
    mix_nsfl = MIXED_LONG_SFB;
    mix_nsfs = MIXED_SHORT_SFB_HI - MIXED_SHORT_SFB_LO;
    {
        int acc = 0;
        int i;
        for ( i = 0; i < mix_nsfl; i++ )
        {
            mix_nBand_l[i] = mix_nBand_l_full[i];
            mix_start_l[i] = acc;
            acc += mix_nBand_l[i];
        }
        mix_start_l[mix_nsfl] = acc;      /* must be 36 */
        acc = 0;
        for ( i = 0; i < mix_nsfs; i++ )
        {
            int s = MIXED_SHORT_SFB_LO + i;
            mix_nBand_s[i] = nBand_s[s];
            mix_start_s[i] = acc;
            acc += mix_nBand_s[i];
        }
        mix_start_s[mix_nsfs] = acc;       /* must be 180 */
    }

    memset ( ix_arg, 0, nchan * 576 * sizeof ( int ) );
    memset ( signx_arg, 0, nchan * 576 * sizeof ( unsigned char ) );

    mix_startup ( xr_nat, sm );

    if ( activeBands <= 0 )
    {
        int ch;
        for ( ch = 0; ch < nchan; ch++ )
            mix_save[ch].bits = 0;
        mix_output ( sf_out, gr_data, ix_arg, signx_arg );
        FeedbackBits = 0;
        return FeedbackBits;
    }

    mix_noise_seek (  );
    mix_scale_factors (  );
    mix_quant (  );

    FeedbackBits = bits = mix_count_bits (  );

    if ( bits < minTargetBits )
        bits = mix_increase_bits ( bits );
    if ( bits > maxTargetBits )
        bits = mix_decrease_bits ( bits );
    if ( bits > maxBits )
        bits = mix_limit_bits ( bits );

    mix_output ( sf_out, gr_data, ix_arg, signx_arg );

    return FeedbackBits;
}
