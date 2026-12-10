/*%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%
 *
 * This file is part of SEP
 *
 * Copyright 1993-2011 Emmanuel Bertin -- IAP/CNRS/UPMC
 * Copyright 2014 SEP developers
 *
 * SEP is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * SEP is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with SEP.  If not, see <http://www.gnu.org/licenses/>.
 *
 *%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%*/

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sep.h"
#include "sepcore.h"

#define BACK_MINGOODFRAC 0.5 /* min frac with good weights*/
#define QUANTIF_NSIGMA 5 /* histogram limits */
#define QUANTIF_NMAXLEVELS 4096 /* max nb of quantif. levels */
#define QUANTIF_AMIN 4 /* min nb of "mode pixels" */

/* Background info in a single mesh*/
typedef struct {
  float mode, mean, sigma; /* Background mode, mean and sigma */
  int64_t * histo; /* Pointer to a histogram */
  int nlevels; /* Nb of histogram bins */
  float qzero, qscale; /* Position of histogram */
  float qhalf; /* half the quantization spacing (0 if not quantized) */
  float rsigma; /* robust noise estimate on a lattice (Sheppard corrected) */
  float lcut, hcut; /* Histogram cuts from the first statistics pass */
} backstruct;

/* Fraction of the lattice spacing relative to the noise above which the
 * splatted histogram's variance is no longer trusted on its own and a direct
 * clipped-node (Sheppard-corrected) noise estimate is computed.  Fine
 * lattices such as ordinary integer ADU stay below this and pay no extra
 * pixel scans. */
#ifndef LATTICE_ROBUST_FRAC
#define LATTICE_ROBUST_FRAC 0.5
#endif

/* Number of histogram bins per lattice cell, at minimum.  Keeping cells
 * resolved enough is important for the variance deconvolution, while the
 * cap bounds the per-pixel splat cost when the spacing is much larger than
 * the noise. */
#ifndef LATTICE_BINS_PER_CELL
#define LATTICE_BINS_PER_CELL 4
#endif

/* Number of samples used to detect the frame-wide quantization lattice. */
#define LATTICE_NSAMPLE 512

/* internal helper functions */
void backstat(
    backstruct * backmesh,
    const PIXTYPE * buf,
    const PIXTYPE * wbuf,
    int64_t bufsize,
    int64_t n,
    int64_t w,
    int64_t bw,
    PIXTYPE maskthresh,
    float * frame_halfstep_p
);
void backhisto(
    backstruct * backmesh,
    const PIXTYPE * buf,
    const PIXTYPE * wbuf,
    int64_t bufsize,
    int64_t n,
    int64_t w,
    int64_t bw,
    PIXTYPE maskthresh
);
int filterback(sep_bkg * bkg, int64_t fw, int64_t fh, double fthresh);
float backguess(backstruct * bkg, float * mean, float * sigma);
int makebackspline(const sep_bkg * bkg, float * map, float * dmap);

static float lattice_halfstep(const float * vals, int64_t n);

/* Quantization helpers.  When pixel values lie on an equally spaced lattice
 * (integer ADU, BSCALE/BZERO-scaled float frames, ...), the histogram-based
 * mode estimator couples to the lattice phase and no longer shifts 1:1 with
 * a constant pedestal.  Detecting the lattice and (i) correcting the
 * clipping variance for the discretization variance (Sheppard's correction)
 * and (ii) replacing the spiky node-aligned histogram with the continuous
 * density it samples (each node splatted as a uniform cell) restores
 * translation invariance. */

/* Robust noise on a quantized mesh.  The splatted histogram resolves the
 * background mode but, when only a handful of lattice nodes span the noise,
 * its hard clipping bins bias the variance.  Instead iterate a +/-3 sigma
 * clip directly on the node values and apply Sheppard's correction for the
 * uniform quantization cell.  This tracks the continuous clipped variance to
 * ~1% while the spacing stays at or below the noise level. */
static float lattice_robust_sigma(
    const PIXTYPE * buf,
    const PIXTYPE * wbuf,
    int64_t h,
    int64_t bw,
    int64_t offset,
    PIXTYPE maskthresh,
    double spacing
) {
  const PIXTYPE *buft, *wbuft;
  int64_t x, y, n, it;
  double mu, sd, g2;

  mu = sd = 0.0;
  n = 0;
  buft = buf;
  if (wbuf) {
    wbuft = wbuf;
    for (y = h; y--; buft += offset, wbuft += offset) {
      for (x = bw; x--;) {
        double pix = *(buft++);
        double wpix = *(wbuft++);
        if (wpix <= maskthresh && pix > -BIG) {
          mu += pix;
          n++;
        }
      }
    }
  } else {
    for (y = h; y--; buft += offset) {
      for (x = bw; x--;) {
        double pix = *(buft++);
        if (pix > -BIG) {
          mu += pix;
          n++;
        }
      }
    }
  }
  if (n < 2) {
    return 0.0f;
  }
  mu /= (double)n;
  buft = buf;
  if (wbuf) {
    wbuft = wbuf;
    for (y = h; y--; buft += offset, wbuft += offset) {
      for (x = bw; x--;) {
        double pix = *(buft++), wpix = *(wbuft++);
        if (wpix <= maskthresh && pix > -BIG) sd += (pix - mu) * (pix - mu);
      }
    }
  } else {
    for (y = h; y--; buft += offset) {
      for (x = bw; x--;) {
        double pix = *(buft++);
        if (pix > -BIG) sd += (pix - mu) * (pix - mu);
      }
    }
  }
  sd = sqrt(sd / (double)n);

  for (it = 0; it < 20; it++) {
    double lo = mu - 3.0 * sd, hi = mu + 3.0 * sd, s = 0.0, s2 = 0.0, nsd;
    int64_t nn = 0;
    buft = buf;
    if (wbuf) {
      wbuft = wbuf;
      for (y = h; y--; buft += offset, wbuft += offset) {
        for (x = bw; x--;) {
          double pix = *(buft++), wpix = *(wbuft++);
          if (wpix <= maskthresh && pix >= lo && pix <= hi) {
            s += pix;
            s2 += pix * pix;
            nn++;
          }
        }
      }
    } else {
      for (y = h; y--; buft += offset) {
        for (x = bw; x--;) {
          double pix = *(buft++);
          if (pix >= lo && pix <= hi) {
            s += pix;
            s2 += pix * pix;
            nn++;
          }
        }
      }
    }
    if (nn < 2) {
      break;
    }
    mu = s / (double)nn;
    nsd = s2 / (double)nn - mu * mu;
    nsd = nsd > 0.0 ? sqrt(nsd) : 0.0;
    if (fabs(nsd - sd) <= 1e-9 * (sd > 0.0 ? sd : 1.0)) {
      sd = nsd;
      break;
    }
    sd = nsd;
  }

  g2 = spacing * spacing / 12.0; /* Sheppard correction for a uniform cell */
  sd = sd * sd - g2;
  return (float)(sd > 0.0 ? sqrt(sd) : 0.0);
}

/* Fixed-point scale for fractional histogram weights on a lattice.  All
 * counts on the lattice path are multiplied by this; backguess only uses
 * ratios of counts, so the common factor is invisible to it. */
#define HISTO_FPSCALE 1024


int sep_background(
    const sep_image * image,
    int64_t bw,
    int64_t bh,
    int64_t fw,
    int64_t fh,
    double fthresh,
    sep_bkg ** bkg
) {
  const BYTE *imt, *maskt;
  int64_t npix; /* size of image */
  int64_t nx, ny, nb; /* number of background boxes in x, y, total */
  int64_t bufsize; /* size of a "row" of boxes in pixels (w*bh) */
  int64_t elsize; /* size (in bytes) of an image array element */
  int64_t melsize; /* size (in bytes) of a mask array element */
  PIXTYPE *buf, *mbuf;
  const PIXTYPE *buft, *mbuft;
  PIXTYPE maskthresh;
  array_converter convert, mconvert;
  backstruct *backmesh, *bm; /* info about each background "box" */
  sep_bkg * bkgout; /* output */
  int64_t j, k, m;
  int status;

  status = RETURN_OK;
  npix = image->w * image->h;
  bufsize = image->w * bh;
  maskthresh = image->maskthresh;
  if (image->mask == NULL) {
    maskthresh = 0.0;
  }

  backmesh = bm = NULL;
  bkgout = NULL;
  buf = mbuf = NULL;
  buft = mbuft = NULL;
  convert = mconvert = NULL;

  /* determine number of background boxes */
  if ((nx = (image->w - 1) / bw + 1) < 1) {
    nx = 1;
  }
  if ((ny = (image->h - 1) / bh + 1) < 1) {
    ny = 1;
  }
  nb = nx * ny;

  /* Allocate temp memory & initialize */
  QCALLOC(backmesh, backstruct, nx, status);
  bm = backmesh;

  /* Allocate the returned struct */
  QMALLOC(bkgout, sep_bkg, 1, status);
  bkgout->w = image->w;
  bkgout->h = image->h;
  bkgout->nx = nx;
  bkgout->ny = ny;
  bkgout->n = nb;
  bkgout->bw = bw;
  bkgout->bh = bh;
  bkgout->back = NULL;
  bkgout->sigma = NULL;
  bkgout->dback = NULL;
  bkgout->dsigma = NULL;
  QMALLOC(bkgout->back, float, nb, status);
  QMALLOC(bkgout->sigma, float, nb, status);
  QMALLOC(bkgout->dback, float, nb, status);
  QMALLOC(bkgout->dsigma, float, nb, status);

  /* cast input array pointers. These are used to step through the arrays. */
  imt = (const BYTE *)image->data;
  maskt = (const BYTE *)image->mask;

  /* get the correct array converter and element size, based on dtype code */
  status = get_array_converter(image->dtype, &convert, &elsize);
  if (status != RETURN_OK) {
    goto exit;
  }
  if (image->mask) {
    status = get_array_converter(image->mdtype, &mconvert, &melsize);
    if (status != RETURN_OK) {
      goto exit;
    }
  }

  /* If the input array type is not PIXTYPE, allocate a buffer to hold
     converted values */
  if (image->dtype != PIXDTYPE) {
    QMALLOC(buf, PIXTYPE, bufsize, status);
    buft = buf;
    if (status != RETURN_OK) {
      goto exit;
    }
  }
  if (image->mask && (image->mdtype != PIXDTYPE)) {
    QMALLOC(mbuf, PIXTYPE, bufsize, status);
    mbuft = mbuf;
    if (status != RETURN_OK) {
      goto exit;
    }
  }

  /* loop over rows of background boxes.
   * (here, we could loop over individual boxes rather than entire
   * rows, but this is convenient for converting the image and mask
   * arrays.  This is also how it is originally done in SExtractor,
   * because the pixel buffers are only read in from disk in
   * increments of a row of background boxes at a time.)
   */
  /* -1 = lattice not yet detected; detection happens on the first good mesh
   * and the result is reused frame-wide. */
  float frame_halfstep = -1.0f;
  for (j = 0; j < ny; j++) {
    /* if the last row, modify the width appropriately*/
    if (j == ny - 1 && npix % bufsize) {
      bufsize = npix % bufsize;
    }

    /* convert this row to PIXTYPE and store in buffer(s)*/
    if (image->dtype != PIXDTYPE) {
      convert(imt, bufsize, buf);
    } else {
      buft = (const PIXTYPE *)imt;
    }

    if (image->mask) {
      if (image->mdtype != PIXDTYPE) {
        mconvert(maskt, bufsize, mbuf);
      } else {
        mbuft = (const PIXTYPE *)maskt;
      }
    }

    /* Get clipped mean, sigma for all boxes in the row */
    backstat(backmesh, buft, mbuft, bufsize, nx, image->w, bw, maskthresh,
             &frame_halfstep);

    /* Allocate histograms in each box in this row. */
    bm = backmesh;
    for (m = nx; m--; bm++) {
      if (bm->mean <= -BIG) {
        bm->histo = NULL;
      } else {
        QCALLOC(bm->histo, int64_t, bm->nlevels, status);
      }
    }
    backhisto(backmesh, buft, mbuft, bufsize, nx, image->w, bw, maskthresh);

    /* Compute background statistics from the histograms */
    bm = backmesh;
    for (m = 0; m < nx; m++, bm++) {
      k = m + nx * j;
      backguess(bm, bkgout->back + k, bkgout->sigma + k);
      free(bm->histo);
      bm->histo = NULL;
    }

    /* increment array pointers to next row of background boxes */
    imt += elsize * bufsize;
    if (image->mask) {
      maskt += melsize * bufsize;
    }
  }

  /* free memory */
  free(buf);
  buf = NULL;
  free(mbuf);
  mbuf = NULL;
  free(backmesh);
  backmesh = NULL;

  /* Median-filter and check suitability of the background map */
  if ((status = filterback(bkgout, fw, fh, fthresh)) != RETURN_OK) {
    goto exit;
  }

  /* Compute 2nd derivatives along the y-direction */
  if ((status = makebackspline(bkgout, bkgout->back, bkgout->dback)) != RETURN_OK) {
    goto exit;
  }
  if ((status = makebackspline(bkgout, bkgout->sigma, bkgout->dsigma)) != RETURN_OK) {
    goto exit;
  }

  *bkg = bkgout;
  return status;

  /* If we encountered a problem, clean up any allocated memory */
exit:
  free(buf);
  free(mbuf);
  if (backmesh) {
    bm = backmesh;
    for (m = 0; m < nx; m++, bm++) {
      free(bm->histo);
    }
  }
  free(backmesh);
  sep_bkg_free(bkgout);
  *bkg = NULL;
  return status;
}

/******************************** backstat **********************************/
/*
Compute robust statistical estimators in a row of meshes.
*/
void backstat(
    backstruct * backmesh,
    const PIXTYPE * buf,
    const PIXTYPE * wbuf,
    int64_t bufsize,
    int64_t n,
    int64_t w,
    int64_t bw,
    PIXTYPE maskthresh,
    float * frame_halfstep_p
) {
  backstruct * bm;
  double pix, wpix, sig, mean, sigma, fullmean, fullsig;
  const PIXTYPE *buft, *wbuft;
  PIXTYPE lcut, hcut;
  float samples[LATTICE_NSAMPLE];
  int64_t m, h, x, y, npix, offset, lastbite;
  int64_t nsamp, sampcap;
  float halfstep;

  h = bufsize / w; /* height of background boxes in this row */
  bm = backmesh;
  offset = w - bw;

  for (m = n; m--; bm++, buf += bw) {
    if (!m && (lastbite = w % bw)) {
      bw = lastbite;
      offset = w - bw;
    }

    mean = sigma = 0.0;
    buft = buf;
    npix = 0;
    nsamp = 0;
    sampcap = LATTICE_NSAMPLE;
    /* Only the first good mesh needs samples, to detect the frame-wide
     * quantization lattice once; later meshes reuse the result. */
    int need_samples = (*frame_halfstep_p < 0.0f);

    /* First pass over every valid (unmasked, non-flagged) pixel.  The
     * first few values are retained to test for a quantization lattice; the
     * spacing is a frame-wide property, so a small leading sample is
     * sufficient and avoids a per-pixel random draw. */
    if (wbuf) {
      wbuft = wbuf;
      for (y = h; y--; buft += offset, wbuft += offset) {
        for (x = bw; x--;) {
          pix = *(buft++);
          if ((wpix = *(wbuft++)) <= maskthresh && pix > -BIG) {
            mean += pix;
            sigma += pix * pix;
            npix++;
            if (need_samples && nsamp < sampcap) {
              samples[nsamp++] = (float)pix;
            }
          }
        }
      }
    } else {
      for (y = h; y--; buft += offset) {
        for (x = bw; x--;) {
          if ((pix = *(buft++)) > -BIG) {
            mean += pix;
            sigma += pix * pix;
            npix++;
            if (need_samples && nsamp < sampcap) {
              samples[nsamp++] = (float)pix;
            }
          }
        }
      }
    }

    /*-- If not enough valid pixels, discard this mesh */
    if ((float)npix < (float)(bw * h * BACK_MINGOODFRAC)) {
      bm->mean = bm->sigma = -BIG;
      bm->qhalf = 0.0f;
      if (wbuf) {
        wbuf += bw;
      }
      continue;
    }

    fullmean = mean / (double)npix;
    fullsig = (sig = sigma / npix - fullmean * fullmean) > 0.0 ? sqrt(sig) : 0.0;

    /* Detect the frame-wide lattice once, on the first good mesh, then reuse
     * its spacing for every mesh (a detector's quantization grid does not
     * change across the frame). */
    if (*frame_halfstep_p < 0.0f) {
      *frame_halfstep_p = lattice_halfstep(samples, nsamp);
    }
    halfstep = *frame_halfstep_p;
    bm->qhalf = halfstep;

    if (halfstep > 0.0f) {
      /* Quantized frame: keep the full-sample statistics.  The histogram is
       * built from every valid pixel (each splatted as a uniform cell) and
       * outlier rejection is left to backguess()'s own clipping, so the
       * noise tails are not removed beforehand by a coarse +/-2 sigma cut
       * that would bias the variance when the spacing is comparable to the
       * noise. */
      double spacing = 2.0 * (double)halfstep;
      double qs = fullsig > 0.0
                      ? (2.0 * QUANTIF_NSIGMA * fullsig
                         / (sqrt(2 / PI) * QUANTIF_NSIGMA / QUANTIF_AMIN * npix + 1.0))
                      : 1.0;
      int nlevels;
      /* Keep each cell between 1 and LATTICE_BINS_PER_CELL bins wide.  The
       * lower bound on qscale is essential: distinct lattice nodes must land
       * in distinct bins, otherwise the node-count-then-splat pass would
       * combine two nodes into one cell at the wrong center. */
      if (qs > spacing) {
        qs = spacing;
      }
      if (qs < spacing / LATTICE_BINS_PER_CELL) {
        qs = spacing / LATTICE_BINS_PER_CELL;
      }
      nlevels = (int)(2.0 * QUANTIF_NSIGMA * fullsig / qs + 1.0);
      if (nlevels < 8) {
        nlevels = 8;
      }
      /* If the lattice is so fine relative to the noise that it cannot be
       * resolved within the bin limit, quantization effects are negligible
       * anyway; use the ordinary integer-histogram path for this mesh. */
      if (nlevels > QUANTIF_NMAXLEVELS) {
        bm->qhalf = 0.0f;
        goto non_lattice;
      }
      bm->mean = (float)fullmean;
      bm->sigma = (float)fullsig;
      /* Only coarse lattices need the extra clipped-node scans; for fine
       * lattices the splat-deconvolved histogram sigma is already accurate. */
      if (fullsig > 0.0 && spacing / fullsig > LATTICE_ROBUST_FRAC) {
        bm->rsigma = lattice_robust_sigma(buf, wbuf, h, bw, offset, maskthresh, spacing);
      } else {
        bm->rsigma = 0.0f;
      }
      bm->nlevels = nlevels;
      bm->qscale = (float)qs;
      bm->qzero = (float)(fullmean - QUANTIF_NSIGMA * fullsig);
      bm->lcut = (PIXTYPE)-BIG;
      bm->hcut = (PIXTYPE)BIG;
      if (wbuf) {
        wbuf += bw;
      }
      continue;
    }

non_lattice:
    /* Non-quantized frame: the original two-pass clipped statistics,
     * unchanged. */
    lcut = bm->lcut = (PIXTYPE)(fullmean - 2.0 * fullsig);
    hcut = bm->hcut = (PIXTYPE)(fullmean + 2.0 * fullsig);
    mean = sigma = 0.0;
    npix = 0;
    buft = buf;

    /* do statistics for this mesh again, with cuts */
    if (wbuf) {
      wbuft = wbuf;
      for (y = h; y--; buft += offset, wbuft += offset) {
        for (x = bw; x--;) {
          pix = *(buft++);
          if ((wpix = *(wbuft++)) <= maskthresh && pix <= hcut && pix >= lcut) {
            mean += pix;
            sigma += pix * pix;
            npix++;
          }
        }
      }
    } else {
      for (y = h; y--; buft += offset) {
        for (x = bw; x--;) {
          pix = *(buft++);
          if (pix <= hcut && pix >= lcut) {
            mean += pix;
            sigma += pix * pix;
            npix++;
          }
        }
      }
    }

    mean /= (double)npix;
    sig = sigma / npix - mean * mean;
    sigma = sig > 0.0 ? sqrt(sig) : 0.0;

    bm->mean = (float)mean;
    bm->sigma = (float)sigma;
    {
      int nlevels = (int)(sqrt(2 / PI) * QUANTIF_NSIGMA / QUANTIF_AMIN * npix + 1);
      if (nlevels > QUANTIF_NMAXLEVELS) {
        nlevels = QUANTIF_NMAXLEVELS;
      }
      bm->nlevels = nlevels;
    }
    bm->qscale = sigma > 0.0 ? (float)(2 * QUANTIF_NSIGMA * sigma / bm->nlevels) : 1.0f;
    bm->qzero = (float)(mean - QUANTIF_NSIGMA * sigma);

    if (wbuf) {
      wbuf += bw;
    }
  }
}

/***************************** lattice_halfstep *****************************/
/*
 * If the sampled pixel values lie on an equally spaced lattice, return half
 * the lattice spacing; otherwise return 0.  The spacing is found as the GCD
 * of gaps above the sample minimum.  Continuously distributed values make
 * the GCD collapse to rounding noise, which is rejected.
 */
static float lattice_halfstep(const float * vals, int64_t n) {
  double vmin, vmax, span, g, tol;
  int64_t i;

  if (n < 8) {
    return 0.0f;
  }
  vmin = vmax = (double)vals[0];
  for (i = 1; i < n; i++) {
    double v = (double)vals[i];
    if (v < vmin) vmin = v;
    if (v > vmax) vmax = v;
  }
  span = vmax - vmin;
  if (!(span > 0.0)) {
    return 0.0f;
  }

  g = 0.0;
  /* The tolerance absorbs float rounding of lattice nodes (e.g. values
   * reconstructed through BSCALE/BZERO).  Because the Euclid-style GCD loop
   * only accepts a sample once its remainder is within this tolerance, a
   * surviving GCD already guarantees every sample lies on a node; no
   * separate verification pass is needed. */
  tol = 1e-5 * span;
  for (i = 0; i < n; i++) {
    double x = (double)vals[i] - vmin;
    double r;
    if (x <= tol) {
      continue;
    }
    if (g <= tol) {
      g = x;
    } else {
      while ((r = fmod(x, g)) > tol) {
        x = g;
        g = r;
      }
    }
    /* The GCD can only shrink; once it is below the smallest spacing that
     * could resolve this range, the data cannot be an acceptable lattice.
     * Bail out early so continuously distributed values cost O(n). */
    if (g <= 1e-4 * span) {
      return 0.0f;
    }
  }

  /* Reject non-lattices whose spacing does not resolve enough of the range. */
  if (!(g > 1e-4 * span) || span < 2.5 * g) {
    return 0.0f;
  }
  return (float)(0.5 * g);
}

/******************************** backhisto *********************************/
/*
Fill histograms in a row of meshes.

For an ordinary (non-quantized) frame this is the original integer-bin
histogram, bit for bit.  When the mesh values lie on a quantization lattice,
each pixel value v is splatted as the uniform density cell [v-h, v+h] (h is
half the lattice spacing): the cell's unit weight is distributed over the
histogram bins it overlaps, in proportion to the overlap.  This replaces the
spiky, node-aligned histogram (whose mode depends on where lattice nodes fall
relative to the bins) with an estimate of the continuous density that was
quantized, which is invariant under a constant pedestal.  Fractional weights
are accumulated in fixed point because the histogram counters are integers.
*/
void backhisto(
    backstruct * backmesh,
    const PIXTYPE * buf,
    const PIXTYPE * wbuf,
    int64_t bufsize,
    int64_t n,
    int64_t w,
    int64_t bw,
    PIXTYPE maskthresh
) {
  backstruct * bm;
  const PIXTYPE *buft, *wbuft;
  float qscale, cste, wpix;
  int64_t * histo;
  int64_t h, m, x, y, nlevels, lastbite, offset, bin;
  int lattice;
  /* Reusable workspace for the lattice node-count-then-splat pass; sized for
   * the largest possible histogram and allocated once for the whole row. */
  int64_t *occ_bin = NULL, *occ_cnt = NULL;
  double *occ_zc = NULL;

  h = bufsize / w;
  bm = backmesh;
  offset = w - bw;
  for (m = 0; m++ < n; bm++, buf += bw) {
    if (m == n && (lastbite = w % bw)) {
      bw = lastbite;
      offset = w - bw;
    }

    /*-- Skip bad meshes */
    if (bm->mean <= -BIG) {
      if (wbuf) {
        wbuf += bw;
      }
      continue;
    }

    nlevels = bm->nlevels;
    histo = bm->histo;
    qscale = bm->qscale;
    cste = 0.499999 - bm->qzero / qscale;
    buft = buf;
    /* Use the phase-correct lattice path only if its workspace is available;
     * otherwise this mesh falls back to the ordinary integer histogram. */
    lattice = (bm->qhalf > 0.0f);
    if (lattice && !occ_bin) {
      occ_bin = (int64_t *)malloc(QUANTIF_NMAXLEVELS * sizeof(int64_t));
      occ_cnt = (int64_t *)malloc(QUANTIF_NMAXLEVELS * sizeof(int64_t));
      occ_zc = (double *)malloc(QUANTIF_NMAXLEVELS * sizeof(double));
      if (!occ_bin || !occ_cnt || !occ_zc) {
        free(occ_bin);
        free(occ_cnt);
        free(occ_zc);
        occ_bin = occ_cnt = NULL;
        occ_zc = NULL;
      }
    }
    if (lattice && !occ_bin) {
      lattice = 0;
      bm->qhalf = 0.0f;
    }

    if (lattice) {
      const double inv_qs = 1.0 / (double)qscale;
      const double cstb = 0.5 - (double)bm->qzero * inv_qs;
      const double halfstep = (double)bm->qhalf;
      const double cellw = 2.0 * halfstep * inv_qs; /* cell width in bin units */
      const double inv_cellw = 1.0 / cellw;
      int64_t nocc = 0;
      int64_t oi;

      /* Pass 1: count pixels into their (single) node bin, one write each,
       * and remember which bins are occupied.  This is as cheap as the
       * ordinary integer histogram. */
      if (wbuf) {
        wbuft = wbuf;
        for (y = h; y--; buft += offset, wbuft += offset) {
          for (x = bw; x--;) {
            double pix = (double)(*(buft++));
            wpix = *(wbuft++);
            if (wpix <= maskthresh && pix > -BIG) {
              double zc = pix * inv_qs + cstb;
              int64_t kb = (int64_t)zc;
              if (kb >= 0 && kb < nlevels) {
                if (histo[kb] == 0) {
                  occ_bin[nocc] = kb;
                  occ_zc[nocc] = zc;
                  nocc++;
                }
                histo[kb]++;
              }
            }
          }
        }
        wbuf += bw;
      } else {
        for (y = h; y--; buft += offset) {
          for (x = bw; x--;) {
            double pix = (double)(*(buft++));
            if (pix > -BIG) {
              double zc = pix * inv_qs + cstb;
              int64_t kb = (int64_t)zc;
              if (kb >= 0 && kb < nlevels) {
                if (histo[kb] == 0) {
                  occ_bin[nocc] = kb;
                  occ_zc[nocc] = zc;
                  nocc++;
                }
                histo[kb]++;
              }
            }
          }
        }
      }

      /* Snapshot the node counts and clear the histogram once.  Cells of
       * adjacent nodes overlap bins (most so when a cell is only one bin
       * wide), so each node must splat into an otherwise empty buffer rather
       * than resetting its own bin, which would erase a neighbour's weight. */
      for (oi = 0; oi < nocc; oi++) {
        occ_cnt[oi] = histo[occ_bin[oi]];
      }
      memset(histo, 0, (size_t)nlevels * sizeof(int64_t));

      /* Pass 2: splat each occupied node's uniform cell into the clean
       * histogram.  Only the handful of occupied nodes are touched. */
      for (oi = 0; oi < nocc; oi++) {
        int64_t c = occ_cnt[oi];
        double zc = occ_zc[oi];
        double a = zc - 0.5 * cellw;
        double b = zc + 0.5 * cellw;
        int64_t k0 = (int64_t)floor(a);
        int64_t k1 = (int64_t)floor(b);
        int64_t k, klo, khi;
        klo = k0 < 0 ? 0 : k0;
        khi = k1 >= nlevels ? nlevels - 1 : k1;
        for (k = klo; k <= khi; k++) {
          double lo = a > (double)k ? a : (double)k;
          double hi = b < (double)(k + 1) ? b : (double)(k + 1);
          double frac = (hi - lo) * inv_cellw; /* in [0,1] */
          histo[k] += (int64_t)((double)c * HISTO_FPSCALE * frac + 0.5);
        }
      }
    } else if (wbuf) {
      wbuft = wbuf;
      for (y = h; y--; buft += offset, wbuft += offset) {
        for (x = bw; x--;) {
          bin = (int64_t)(*(buft++) / qscale + cste);
          if ((wpix = *(wbuft++)) <= maskthresh && bin < nlevels && bin >= 0) {
            (*(histo + bin))++;
          }
        }
      }
      wbuf += bw;
    } else {
      for (y = h; y--; buft += offset) {
        for (x = bw; x--;) {
          bin = (int64_t)(*(buft++) / qscale + cste);

          if (bin >= 0 && bin < nlevels) {
            (*(histo + bin))++;
          }
        }
      }
    }
  }
  free(occ_bin);
  free(occ_cnt);
  free(occ_zc);
}

/******************************* backguess **********************************/
/*
Estimate the background from a histogram;
*/
float backguess(backstruct * bkg, float * mean, float * sigma)
#define EPS (1e-4) /* a small number */

{
  int64_t *histo, *hilow, *hihigh, *histot;
  unsigned long lowsum, highsum, sum;
  double ftemp, mea, sig, sig1, med, dpix;
  int64_t i, n, lcut, hcut, nlevelsm1, pix;

  /* Leave here if the mesh is already classified as `bad' */
  if (bkg->mean <= -BIG) {
    *mean = *sigma = -BIG;
    return -BIG;
  }

  histo = bkg->histo;
  hcut = nlevelsm1 = bkg->nlevels - 1;
  lcut = 0;

  /* The histogram holds the splatted, phase-invariant density.  Its clipping
   * iteration is left exactly as in the integer-histogram path: any variance
   * correction here would feed back into the +/-3 sigma cuts and collapse
   * them.  Fine lattices need no correction (the uniform-cell variance is
   * negligible relative to the noise), while coarse lattices report the
   * separately computed, Sheppard-corrected node sigma (rsigma). */
  sig = 10.0 * nlevelsm1;
  sig1 = 1.0;
  mea = med = bkg->mean;

  /* iterate until sigma converges or drops below 0.1 (up to 100 iterations) */
  for (n = 100; n-- && (sig >= 0.1) && (fabs(sig / sig1 - 1.0) > EPS);) {
    sig1 = sig;
    sum = mea = sig = 0.0;
    lowsum = highsum = 0;
    histot = hilow = histo + lcut;
    hihigh = histo + hcut;

    for (i = lcut; i <= hcut; i++) {
      if (lowsum < highsum) {
        lowsum += *(hilow++);
      } else {
        highsum += *(hihigh--);
      }
      sum += (pix = *(histot++));
      mea += (dpix = (double)pix * i);
      sig += dpix * i;
    }

    med = hihigh >= histo ? ((hihigh - histo) + 0.5
                             + ((double)highsum - lowsum)
                                   / (2.0 * (*hilow > *hihigh ? *hilow : *hihigh)))
                          : 0.0;
    if (sum) {
      mea /= (double)sum;
      sig = sig / sum - mea * mea;
    }

    sig = sig > 0.0 ? sqrt(sig) : 0.0;
    lcut = (ftemp = med - 3.0 * sig) > 0.0
               ? (int64_t)(ftemp > 0.0 ? ftemp + 0.5 : ftemp - 0.5)
               : 0;
    hcut = (ftemp = med + 3.0 * sig) < nlevelsm1
               ? (int64_t)(ftemp > 0.0 ? ftemp + 0.5 : ftemp - 0.5)
               : nlevelsm1;
  }
  *mean = fabs(sig) > 0.0
              ? (fabs(bkg->sigma / (sig * bkg->qscale) - 1) < 0.0
                     ? bkg->qzero + mea * bkg->qscale
                     : (fabs((mea - med) / sig) < 0.3
                            ? bkg->qzero + (2.5 * med - 1.5 * mea) * bkg->qscale
                            : bkg->qzero + med * bkg->qscale))
              : bkg->qzero + mea * bkg->qscale;

  /* Reported noise: on a coarse lattice use the directly clipped,
   * Sheppard-corrected node moments (unbiased with only a few nodes per
   * sigma); otherwise use the splat-deconvolved histogram sigma. */
  if (bkg->qhalf > 0.0f && bkg->rsigma > 0.0f) {
    *sigma = bkg->rsigma;
  } else {
    *sigma = sig * bkg->qscale;
  }

  return *mean;
}

/****************************************************************************/

int filterback(sep_bkg * bkg, int64_t fw, int64_t fh, double fthresh)
/* Median filterthe background map to remove the contribution
 * from bright sources. */
{
  float *back, *sigma, *back2, *sigma2, *bmask, *smask, *sigmat;
  float d2, d2min, med, val, sval;
  int64_t i, px, py, np, nx, ny, npx, npx2, npy, npy2, dpx, dpy, x, y, nmin;
  int status;

  status = RETURN_OK;
  bmask = smask = back2 = sigma2 = NULL;

  nx = bkg->nx;
  ny = bkg->ny;
  np = bkg->n;
  npx = fw / 2;
  npy = fh / 2;
  npy *= nx;

  QMALLOC(bmask, float, (2 * npx + 1) * (2 * npy + 1), status);
  QMALLOC(smask, float, (2 * npx + 1) * (2 * npy + 1), status);
  QMALLOC(back2, float, np, status);
  QMALLOC(sigma2, float, np, status);

  back = bkg->back;
  sigma = bkg->sigma;
  val = sval = 0.0; /* to avoid gcc -Wall warnings */

  /* Look for `bad' meshes and interpolate them if necessary.
   * The original implementation scanned every mesh for each bad one,
   * O(n_bad * n_mesh), which dominates runtime on frames with large masked
   * regions.  Search outward in expanding rings instead: each bad mesh is
   * filled from the nearest valid mesh(es), and the search stops as soon as
   * the next ring cannot contain a closer mesh.  The selected meshes and
   * their averaging are identical to the full scan (including equidistant
   * ties), but each bad mesh only touches a small neighborhood. */
  {
    int any_good = 0;
    for (i = 0; i < np; i++) {
      if (back[i] > -BIG) {
        any_good = 1;
        break;
      }
    }
    if (!any_good) {
      /* No valid mesh at all: match the old fallback (nmin == 0). */
      for (i = 0; i < np; i++) {
        back2[i] = 0.0f;
        sigma[i] = 1.0f;
      }
    } else {
      for (i = 0, py = 0; py < ny; py++) {
        for (px = 0; px < nx; px++, i++) {
          if ((back2[i] = back[i]) > -BIG) {
            continue;
          }
          d2min = BIG;
          nmin = 0;
          val = sval = 0.0f;
          /* The whole grid is covered once the ring radius reaches the
           * larger grid dimension. */
          const int64_t rmax = (nx > ny ? nx : ny);
          for (int64_t r = 0;; r++) {
            float ringmin = BIG;
            float ringval = 0.0f, ringsig = 0.0f;
            int64_t ringn = 0;
            int64_t d, qx, qy, j2;

            /* helper-style accumulation over one candidate cell */
#define RING_CELL(XX, YY)                                                  \
              do {                                                         \
                qx = (XX);                                                 \
                qy = (YY);                                                 \
                if (qx >= 0 && qx < nx && qy >= 0 && qy < ny) {           \
                  j2 = qy * nx + qx;                                       \
                  if (back[j2] > -BIG) {                                   \
                    d2 = (float)(qx - px) * (qx - px)                      \
                         + (float)(qy - py) * (qy - py);                   \
                    if (d2 < ringmin) {                                    \
                      ringmin = d2;                                        \
                      ringval = back[j2];                                  \
                      ringsig = sigma[j2];                                 \
                      ringn = 1;                                           \
                    } else if (d2 == ringmin) {                            \
                      ringval += back[j2];                                 \
                      ringsig += sigma[j2];                                \
                      ringn++;                                             \
                    }                                                      \
                  }                                                        \
                }                                                          \
              } while (0)

            /* Enumerate the ring perimeter in raster (y-major, x-ascending)
             * order, the same order in which the original full scan visits
             * cells, so equidistant ties are summed in an identical float
             * sequence. */
            /* top edge */
            qy = py - r;
            if (qy >= 0 && qy < ny) {
              for (d = -r; d <= r; d++) {
                RING_CELL(px + d, qy);
              }
            }
            /* middle rows: only the left and right perimeter columns */
            for (qy = py - r + 1; qy <= py + r - 1; qy++) {
              if (qy < 0 || qy >= ny) {
                continue;
              }
              RING_CELL(px - r, qy);
              if (r != 0) {
                RING_CELL(px + r, qy);
              }
            }
            /* bottom edge */
            qy = py + r;
            if (r != 0 && qy >= 0 && qy < ny) {
              for (d = -r; d <= r; d++) {
                RING_CELL(px + d, qy);
              }
            }
#undef RING_CELL

            if (ringn) {
              if (ringmin < d2min) {
                d2min = ringmin;
                val = ringval;
                sval = ringsig;
                nmin = ringn;
              } else if (ringmin == d2min) {
                val += ringval;
                sval += ringsig;
                nmin += ringn;
              }
            }
            /* The closest any cell on a later (larger) ring can be is the
             * axial distance r+1 squared.  Stop once the best distance is
             * strictly inside that, so equidistant ties on the next ring
             * are still collected before we finish.  The rmax guard covers
             * the case where no valid mesh has been reached yet on a
             * non-square grid. */
            {
              float next2 = (float)(r + 1) * (r + 1);
              if (d2min < next2 || r >= rmax) {
                break;
              }
            }
          }
          back2[i] = nmin ? val / nmin : 0.0f;
          sigma[i] = nmin ? sval / nmin : 1.0f;
        }
      }
    }
  }
  memcpy(back, back2, (size_t)np * sizeof(float));

  /* Do the actual filtering */
  for (py = 0; py < np; py += nx) {
    npy2 = np - py - nx;
    if (npy2 > npy) {
      npy2 = npy;
    }
    if (npy2 > py) {
      npy2 = py;
    }
    for (px = 0; px < nx; px++) {
      npx2 = nx - px - 1;
      if (npx2 > npx) {
        npx2 = npx;
      }
      if (npx2 > px) {
        npx2 = px;
      }
      i = 0;
      for (dpy = -npy2; dpy <= npy2; dpy += nx) {
        y = py + dpy;
        for (dpx = -npx2; dpx <= npx2; dpx++) {
          x = px + dpx;
          bmask[i] = back[x + y];
          smask[i++] = sigma[x + y];
        }
      }
      if (fabs((med = fqmedian(bmask, i)) - back[px + py]) >= fthresh) {
        back2[px + py] = med;
        sigma2[px + py] = fqmedian(smask, i);
      } else {
        back2[px + py] = back[px + py];
        sigma2[px + py] = sigma[px + py];
      }
    }
  }

  free(bmask);
  free(smask);
  bmask = smask = NULL;
  memcpy(back, back2, np * sizeof(float));
  bkg->global = fqmedian(back2, np);
  free(back2);
  back2 = NULL;
  memcpy(sigma, sigma2, np * sizeof(float));
  bkg->globalrms = fqmedian(sigma2, np);

  if (bkg->globalrms <= 0.0) {
    sigmat = sigma2 + np;
    for (i = np; i-- && *(--sigmat) > 0.0;)
      ;
    if (i >= 0 && i < (np - 1)) {
      bkg->globalrms = fqmedian(sigmat + 1, np - 1 - i);
    } else {
      bkg->globalrms = 1.0;
    }
  }

  free(sigma2);
  sigma2 = NULL;

  return status;

exit:
  if (bmask) {
    free(bmask);
  }
  if (smask) {
    free(smask);
  }
  if (back2) {
    free(back2);
  }
  if (sigma2) {
    free(sigma2);
  }
  return status;
}


/******************************* makebackspline ******************************/
/*
 * Pre-compute 2nd derivatives along the y direction at background nodes.
 */
int makebackspline(const sep_bkg * bkg, float * map, float * dmap) {
  int64_t x, y, nbx, nby, nbym1;
  int status;
  float *dmapt, *mapt, *u, temp;
  u = NULL;
  status = RETURN_OK;

  nbx = bkg->nx;
  nby = bkg->ny;
  nbym1 = nby - 1;
  for (x = 0; x < nbx; x++) {
    mapt = map + x;
    dmapt = dmap + x;
    if (nby > 1) {
      QMALLOC(u, float, nbym1, status); /* temporary array */
      *dmapt = *u = 0.0; /* "natural" lower boundary condition */
      mapt += nbx;
      for (y = 1; y < nbym1; y++, mapt += nbx) {
        temp = -1 / (*dmapt + 4);
        *(dmapt += nbx) = temp;
        temp *= *(u++) - 6 * (*(mapt + nbx) + *(mapt - nbx) - 2 * *mapt);
        *u = temp;
      }
      *(dmapt += nbx) = 0.0; /* "natural" upper boundary condition */
      for (y = nby - 2; y--;) {
        temp = *dmapt;
        dmapt -= nbx;
        *dmapt = (*dmapt * temp + *(u--)) / 6.0;
      }
      free(u);
      u = NULL;
    } else {
      *dmapt = 0.0;
    }
  }

  return status;

exit:
  if (u) {
    free(u);
  }
  return status;
}

/*****************************************************************************/

float sep_bkg_global(const sep_bkg * bkg) {
  return bkg->global;
}

float sep_bkg_globalrms(const sep_bkg * bkg) {
  return bkg->globalrms;
}


/*****************************************************************************/

float sep_bkg_pix(const sep_bkg * bkg, int64_t x, int64_t y)
/*
 * return background at position x,y.
 * (linear interpolation between background map vertices).
 */
{
  int64_t nx, ny, xl, yl, pos;
  double dx, dy, cdx;
  float * b;
  float b0, b1, b2, b3;

  b = bkg->back;
  nx = bkg->nx;
  ny = bkg->ny;

  dx = (double)x / bkg->bw - 0.5;
  dy = (double)y / bkg->bh - 0.5;
  dx -= (xl = (int64_t)dx);
  dy -= (yl = (int64_t)dy);

  if (xl < 0) {
    xl = 0;
    dx -= 1.0;
  } else if (xl >= nx - 1) {
    xl = nx < 2 ? 0 : nx - 2;
    dx += 1.0;
  }

  if (yl < 0) {
    yl = 0;
    dy -= 1.0;
  } else if (yl >= ny - 1) {
    yl = ny < 2 ? 0 : ny - 2;
    dy += 1.0;
  }

  pos = yl * nx + xl;
  cdx = 1 - dx;

  b0 = *(b += pos); /* consider when nbackx or nbacky = 1 */
  b1 = nx < 2 ? b0 : *(++b);
  b2 = ny < 2 ? *b : *(b += nx);
  b3 = nx < 2 ? *b : *(--b);

  return (float)((1 - dy) * (cdx * b0 + dx * b1) + dy * (dx * b2 + cdx * b3));
}


/*****************************************************************************/

int bkg_line_flt_internal(
    const sep_bkg * bkg, float * values, float * dvalues, int64_t y, float * line
)
/* Interpolate background at line y (bicubic spline interpolation between
 * background map vertices) and save to line.
 * (values, dvalues) is either (bkg->back, bkg->dback) or
 * (bkg->sigma, bkg->dsigma) depending on whether the background value or rms
 * is being evaluated. */
{
  int64_t i, j, x, yl, nbx, nbxm1, nby, nx, width, ystep, changepoint;
  int status;
  float dx, dx0, dy, dy3, cdx, cdy, cdy3, temp, xstep;
  float *nodebuf, *dnodebuf, *u;
  float *node, *nodep, *dnode, *blo, *bhi, *dblo, *dbhi;

  status = RETURN_OK;
  nodebuf = node = NULL;
  dnodebuf = dnode = NULL;
  u = NULL;

  width = bkg->w;
  nbx = bkg->nx;
  nbxm1 = nbx - 1;
  nby = bkg->ny;
  if (nby > 1) {
    dy = (float)y / bkg->bh - 0.5;
    dy -= (yl = (int64_t)dy);
    if (yl < 0) {
      yl = 0;
      dy -= 1.0;
    } else if (yl >= nby - 1) {
      yl = nby < 2 ? 0 : nby - 2;
      dy += 1.0;
    }
    /*-- Interpolation along y for each node */
    cdy = 1 - dy;
    dy3 = (dy * dy * dy - dy);
    cdy3 = (cdy * cdy * cdy - cdy);
    ystep = nbx * yl;
    blo = values + ystep;
    bhi = blo + nbx;
    dblo = dvalues + ystep;
    dbhi = dblo + nbx;
    QMALLOC(nodebuf, float, nbx, status); /* Interpolated background */
    nodep = node = nodebuf;
    for (x = nbx; x--;) {
      *(nodep++) = cdy * *(blo++) + dy * *(bhi++) + cdy3 * *(dblo++) + dy3 * *(dbhi++);
    }

    /*-- Computation of 2nd derivatives along x */
    QMALLOC(dnodebuf, float, nbx, status); /* 2nd derivative along x */
    dnode = dnodebuf;
    if (nbx > 1) {
      QMALLOC(u, float, nbxm1, status); /* temporary array */
      *dnode = *u = 0.0; /* "natural" lower boundary condition */
      nodep = node + 1;
      for (x = nbxm1; --x; nodep++) {
        temp = -1 / (*(dnode++) + 4);
        *dnode = temp;
        temp *= *(u++) - 6 * (*(nodep + 1) + *(nodep - 1) - 2 * *nodep);
        *u = temp;
      }
      *(++dnode) = 0.0; /* "natural" upper boundary condition */
      for (x = nbx - 2; x--;) {
        temp = *(dnode--);
        *dnode = (*dnode * temp + *(u--)) / 6.0;
      }
      free(u);
      u = NULL;
      dnode--;
    }
  } else {
    /*-- No interpolation and no new 2nd derivatives needed along y */
    node = values;
    dnode = dvalues;
  }

  /*-- Interpolation along x */
  if (nbx > 1) {
    nx = bkg->bw;
    xstep = 1.0 / nx;
    changepoint = nx / 2;
    dx = (xstep - 1) / 2; /* dx of the first pixel in the row */
    dx0 = ((nx + 1) % 2) * xstep / 2; /* dx of the 1st pixel right to a bkgnd node */
    blo = node;
    bhi = node + 1;
    dblo = dnode;
    dbhi = dnode + 1;
    for (x = i = 0, j = width; j--; i++, dx += xstep) {
      if (i == changepoint && x > 0 && x < nbxm1) {
        blo++;
        bhi++;
        dblo++;
        dbhi++;
        dx = dx0;
      }
      cdx = 1 - dx;

      *(line++) = (float)(cdx * (*blo + (cdx * cdx - 1) * *dblo)
                          + dx * (*bhi + (dx * dx - 1) * *dbhi));

      if (i == nx) {
        x++;
        i = 0;
      }
    }
  } else {
    for (j = width; j--;) {
      *(line++) = (float)*node;
    }
  }

exit:
  if (nodebuf) {
    free(nodebuf);
  }
  if (dnodebuf) {
    free(dnodebuf);
  }
  if (u) {
    free(u);
  }
  return status;
}

int sep_bkg_line_flt(const sep_bkg * bkg, int64_t y, float * line)
/* Interpolate background at line y (bicubic spline interpolation between
 * background map vertices) and save to line */
{
  return bkg_line_flt_internal(bkg, bkg->back, bkg->dback, y, line);
}

/*****************************************************************************/

int sep_bkg_rmsline_flt(const sep_bkg * bkg, int64_t y, float * line)
/* Interpolate background rms at line y (bicubic spline interpolation between
 * background map vertices) and save to line */
{
  return bkg_line_flt_internal(bkg, bkg->sigma, bkg->dsigma, y, line);
}

/*****************************************************************************/
/* Multiple dtype functions and convenience functions.
 * These mostly wrap the two "line" functions above. */

int sep_bkg_line(const sep_bkg * bkg, int64_t y, void * line, int dtype) {
  array_writer write_array;
  int64_t size;
  int status;
  float * tmpline;

  if (dtype == SEP_TFLOAT) {
    return sep_bkg_line_flt(bkg, y, (float *)line);
  }

  tmpline = NULL;

  status = get_array_writer(dtype, &write_array, &size);
  if (status != RETURN_OK) {
    goto exit;
  }

  QMALLOC(tmpline, float, bkg->w, status);
  status = sep_bkg_line_flt(bkg, y, tmpline);
  if (status != RETURN_OK) {
    goto exit;
  }

  /* write to desired output type */
  write_array(tmpline, bkg->w, line);

exit:
  free(tmpline);
  return status;
}

int sep_bkg_rmsline(const sep_bkg * bkg, int64_t y, void * line, int dtype) {
  array_writer write_array;
  int64_t size;
  int status;
  float * tmpline;

  if (dtype == SEP_TFLOAT) {
    return sep_bkg_rmsline_flt(bkg, y, (float *)line);
  }

  tmpline = NULL;

  status = get_array_writer(dtype, &write_array, &size);
  if (status != RETURN_OK) {
    goto exit;
  }

  QMALLOC(tmpline, float, bkg->w, status);
  status = sep_bkg_rmsline_flt(bkg, y, tmpline);
  if (status != RETURN_OK) {
    goto exit;
  }

  /* write to desired output type */
  write_array(tmpline, bkg->w, line);

exit:
  free(tmpline);
  return status;
}

int sep_bkg_array(const sep_bkg * bkg, void * arr, int dtype) {
  int64_t y, width, size;
  int status;
  array_writer write_array;
  float * tmpline;
  BYTE * line;

  tmpline = NULL;
  status = RETURN_OK;
  width = bkg->w;

  if (dtype == SEP_TFLOAT) {
    tmpline = (float *)arr;
    for (y = 0; y < bkg->h; y++, tmpline += width) {
      if ((status = sep_bkg_line_flt(bkg, y, tmpline)) != RETURN_OK) {
        return status;
      }
    }
    return status;
  }

  if ((status = get_array_writer(dtype, &write_array, &size)) != RETURN_OK) {
    goto exit;
  }

  QMALLOC(tmpline, float, width, status);

  line = (BYTE *)arr;
  for (y = 0; y < bkg->h; y++, line += size * width) {
    if ((status = sep_bkg_line_flt(bkg, y, tmpline)) != RETURN_OK) {
      goto exit;
    }
    write_array(tmpline, width, line);
  }

exit:
  free(tmpline);
  return status;
}

int sep_bkg_rmsarray(const sep_bkg * bkg, void * arr, int dtype) {
  int64_t y, width, size;
  int status;
  array_writer write_array;
  float * tmpline;
  BYTE * line;

  tmpline = NULL;
  status = RETURN_OK;
  width = bkg->w;

  if (dtype == SEP_TFLOAT) {
    tmpline = (float *)arr;
    for (y = 0; y < bkg->h; y++, tmpline += width) {
      if ((status = sep_bkg_rmsline_flt(bkg, y, tmpline)) != RETURN_OK) {
        return status;
      }
    }
    return status;
  }

  if ((status = get_array_writer(dtype, &write_array, &size)) != RETURN_OK) {
    goto exit;
  }

  QMALLOC(tmpline, float, width, status);

  line = (BYTE *)arr;
  for (y = 0; y < bkg->h; y++, line += size * width) {
    if ((status = sep_bkg_rmsline_flt(bkg, y, tmpline)) != RETURN_OK) {
      goto exit;
    }
    write_array(tmpline, width, line);
  }

exit:
  free(tmpline);
  return status;
}

int sep_bkg_subline(const sep_bkg * bkg, int64_t y, void * line, int dtype) {
  array_writer subtract_array;
  int status;
  int64_t size;
  PIXTYPE * tmpline;

  tmpline = NULL;
  status = RETURN_OK;

  QMALLOC(tmpline, PIXTYPE, bkg->w, status);

  status = sep_bkg_line_flt(bkg, y, tmpline);
  if (status != RETURN_OK) {
    goto exit;
  }

  status = get_array_subtractor(dtype, &subtract_array, &size);
  if (status != RETURN_OK) {
    goto exit;
  }

  subtract_array(tmpline, bkg->w, line);

exit:
  free(tmpline);
  return status;
}

int sep_bkg_subarray(const sep_bkg * bkg, void * arr, int dtype) {
  array_writer subtract_array;
  int64_t y, size, width;
  int status;
  PIXTYPE * tmpline;
  BYTE * arrt;

  tmpline = NULL;
  status = RETURN_OK;
  width = bkg->w;
  arrt = (BYTE *)arr;

  QMALLOC(tmpline, PIXTYPE, width, status);

  status = get_array_subtractor(dtype, &subtract_array, &size);
  if (status != RETURN_OK) {
    goto exit;
  }

  for (y = 0; y < bkg->h; y++, arrt += (width * size)) {
    if ((status = sep_bkg_line_flt(bkg, y, tmpline)) != RETURN_OK) {
      goto exit;
    }
    subtract_array(tmpline, width, arrt);
  }

exit:
  free(tmpline);
  return status;
}

/*****************************************************************************/

void sep_bkg_free(sep_bkg * bkg) {
  if (bkg) {
    free(bkg->back);
    free(bkg->dback);
    free(bkg->sigma);
    free(bkg->dsigma);
  }
  free(bkg);
}
