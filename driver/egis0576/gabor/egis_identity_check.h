/*
 * egis_identity_check.h -- clean-room fine-residual and phase-dislocation
 * identity verification stage for the Gabor front-end.
 *
 * Copyright (C) 2026 libfprint-egis0576 contributors
 *
 * Pure C99 + libm, header-only, included from egis_match_gabor.c after its
 * static helpers (eg_refl, eg_blur, eg_normalise, eg_orientation, eg_period,
 * eg_cmp_double, eg_bilinear_u8, EgScratch) are defined. All temporary buffers
 * live on the heap so stack usage stays well under 4 kB (libfprint GTask limit).
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */
#pragma once

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef EG_ID_GW
#define EG_ID_GW (2 * EM_W)
#endif
#ifndef EG_ID_GH
#define EG_ID_GH (2 * EM_H)
#endif
#define EG_ID_GN (EG_ID_GW * EG_ID_GH)

#define EG_ID_MAX_SINGS      64
#define EG_ID_SING_DEDUP_R2  (2.5 * 2.5)
#define EG_ID_SING_MATCH_R2  (3.0 * 3.0)
#define EG_ID_SING_MARGIN    3
#define EG_ID_WIND_THRESH    4.5
/* 4% of frame RMS quadrature amplitude keeps genuine vortex cores (observed
 * down to ~0.079 * RMS on the 2x2 perimeter) while rejecting flat noise. */
#define EG_ID_SING_AMP_FRAC  0.04
/* Bound fallback hypothesis generation to the top-12 singularities per frame
 * (sorted by loop amplitude) and evaluate at most 3 hypotheses by vote count
 * so worst-case latency stays well under the 10 ms budget. */
#define EG_ID_FB_MAX_SINGS   12
#define EG_ID_MAX_HYP        3
/* Minimum baseline between a singularity pair (px) for stable angle recovery,
 * pair-length tolerance (px) for elastic warp, and extra rotation slack (deg)
 * covering worst-case angular quantization (EG_ROT_STEP / 2 = 1.25 deg). */
#define EG_ID_FB_PAIR_MIN_DIST 3.0
#define EG_ID_FB_DIST_TOL      3.0
#define EG_ID_FB_ROT_MARGIN    1.5

#define EG_ID_BLK_SIZE       16
#define EG_ID_BLK_STEP       8
#define EG_ID_BLK_PIX        (EG_ID_BLK_SIZE * EG_ID_BLK_SIZE)
#define EG_ID_BLK_MIN_VALID  ((EG_ID_BLK_PIX * 7 + 9) / 10)   /* >= 70% */
#define EG_ID_MAX_BLKS       (((EM_W - EG_ID_BLK_SIZE) / EG_ID_BLK_STEP + 1) * \
                              ((EM_H - EG_ID_BLK_SIZE) / EG_ID_BLK_STEP + 1))

typedef struct
{
  double x;
  double y;
  int    sign;     /* +1 or -1 phase winding */
  double ref_th;   /* steering normal angle of the cell (rad) */
  double amp;      /* mean quadrature amplitude around the loop */
} EgIdSing;

typedef struct
{
  double   *gcos;
  double   *gsin;
  double   *resid;
  double   *steer;
  uint8_t  *sup;
  EgIdSing *sings;
  int       nsings;
} EgIdFeat;

typedef struct
{
  double *gcos_cur;
  double *gcos_best;
  double *resid_grid;
  double *block_resids;
  uint8_t *sup_cur;
  uint8_t *sup_best;
} EgIdWork;

typedef struct
{
  int    dx;
  int    dy;
  double rot_deg;
  int    votes;
} EgIdHyp;

static inline int
eg_id_clamp (int v, int n)
{
  if (v < 0)
    return 0;
  if (v >= n)
    return n - 1;
  return v;
}

static inline double
eg_id_wrap (double d)
{
  while (d > EG_PI)
    d -= 2.0 * EG_PI;
  while (d <= -EG_PI)
    d += 2.0 * EG_PI;
  return d;
}

/* Catmull-Rom 1-D cubic interpolation on [p1, p2] for t in [0, 1]. */
static inline double
eg_id_cubic (double p0, double p1, double p2, double p3, double t)
{
  double t2 = t * t;
  double t3 = t2 * t;

  return 0.5 * ((2.0 * p1)
                + (-p0 + p2) * t
                + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2
                + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
}

/* Catmull-Rom 2-D bicubic sampling matching (x, y) pixel centers. */
static double
eg_bicubic (const double *src, double sx, double sy)
{
  int x1 = (int) floor (sx);
  int y1 = (int) floor (sy);
  double fx = sx - x1;
  double fy = sy - y1;
  double rows[4];

  for (int j = -1; j <= 2; j++)
    {
      int yy = eg_id_clamp (y1 + j, EM_H);
      const double *row = src + yy * EM_W;
      double p0 = row[eg_id_clamp (x1 - 1, EM_W)];
      double p1 = row[eg_id_clamp (x1, EM_W)];
      double p2 = row[eg_id_clamp (x1 + 1, EM_W)];
      double p3 = row[eg_id_clamp (x1 + 2, EM_W)];
      rows[j + 1] = eg_id_cubic (p0, p1, p2, p3, fx);
    }
  return eg_id_cubic (rows[0], rows[1], rows[2], rows[3], fy);
}

static void
eg_id_feat_free (EgIdFeat *f)
{
  free (f->gcos);
  free (f->gsin);
  free (f->resid);
  free (f->steer);
  free (f->sup);
  free (f->sings);
  memset (f, 0, sizeof *f);
}

static int
eg_id_feat_alloc (EgIdFeat *f)
{
  memset (f, 0, sizeof *f);
  f->gcos = malloc (EM_N * sizeof (double));
  f->gsin = malloc (EM_N * sizeof (double));
  f->resid = malloc (EM_N * sizeof (double));
  f->steer = malloc (EM_N * sizeof (double));
  f->sup = malloc (EM_N);
  f->sings = malloc (EG_ID_MAX_SINGS * sizeof (EgIdSing));
  if (!f->gcos || !f->gsin || !f->resid || !f->steer || !f->sup || !f->sings)
    {
      eg_id_feat_free (f);
      return 0;
    }
  return 1;
}

static void
eg_id_work_free (EgIdWork *w)
{
  free (w->gcos_cur);
  free (w->gcos_best);
  free (w->resid_grid);
  free (w->block_resids);
  free (w->sup_cur);
  free (w->sup_best);
  memset (w, 0, sizeof *w);
}

static int
eg_id_work_alloc (EgIdWork *w)
{
  memset (w, 0, sizeof *w);
  w->gcos_cur = malloc (EG_ID_GN * sizeof (double));
  w->gcos_best = malloc (EG_ID_GN * sizeof (double));
  w->resid_grid = malloc (EG_ID_GN * sizeof (double));
  w->block_resids = malloc (EG_ID_MAX_BLKS * sizeof (double));
  w->sup_cur = malloc (EG_ID_GN);
  w->sup_best = malloc (EG_ID_GN);
  if (!w->gcos_cur || !w->gcos_best || !w->resid_grid ||
      !w->block_resids || !w->sup_cur || !w->sup_best)
    {
      eg_id_work_free (w);
      return 0;
    }
  return 1;
}

/* Single-pass quadrature Gabor bank (even cos + odd sin, zero-mean kernels),
 * heap-allocated to avoid putting ~30 kB on the caller's stack. */
static int
eg_id_quad_gabor (const double *norm, const double *ridge, double period,
                  double *gcos, double *gsin, double *steer)
{
  const size_t ksz = (size_t) EG_KS * EG_KS;
  const size_t bsz = (size_t) EG_NDIR * ksz;
  double *bank_cos = malloc (bsz * sizeof (double));
  double *bank_sin = malloc (bsz * sizeof (double));
  double *bank_th = malloc (EG_NDIR * sizeof (double));
  const double sx = EG_GSX, sy = EG_GSY;

  if (!bank_cos || !bank_sin || !bank_th)
    {
      free (bank_cos);
      free (bank_sin);
      free (bank_th);
      return 0;
    }

  for (int d = 0; d < EG_NDIR; d++)
    {
      double th = EG_PI * d / EG_NDIR;
      double ct = cos (th), st = sin (th);
      double mean_c = 0.0, mean_s = 0.0;
      double *kc = bank_cos + (size_t) d * ksz;
      double *ks = bank_sin + (size_t) d * ksz;

      bank_th[d] = th;
      for (int j = -EG_KR; j <= EG_KR; j++)
        for (int i = -EG_KR; i <= EG_KR; i++)
          {
            double xr = i * ct + j * st;
            double yr = -i * st + j * ct;
            double env = exp (-(xr * xr / (2.0 * sx * sx) + yr * yr / (2.0 * sy * sy)));
            double arg = 2.0 * EG_PI * xr / period;
            double gc = env * cos (arg);
            double gs = env * sin (arg);
            int idx = (j + EG_KR) * EG_KS + (i + EG_KR);
            kc[idx] = gc;
            ks[idx] = gs;
            mean_c += gc;
            mean_s += gs;
          }
      mean_c /= (double) ksz;
      mean_s /= (double) ksz;
      for (size_t i = 0; i < ksz; i++)
        {
          kc[i] -= mean_c;
          ks[i] -= mean_s;
        }
    }

  for (int y = 0; y < EM_H; y++)
    for (int x = 0; x < EM_W; x++)
      {
        int i = y * EM_W + x;
        int d = (int) lround ((ridge[i] + EG_PI / 2.0) / (EG_PI / EG_NDIR));
        const double *kc, *ks;
        double acc_c = 0.0, acc_s = 0.0;

        d %= EG_NDIR;
        if (d < 0)
          d += EG_NDIR;
        steer[i] = bank_th[d];
        kc = bank_cos + (size_t) d * ksz;
        ks = bank_sin + (size_t) d * ksz;
        for (int j = -EG_KR; j <= EG_KR; j++)
          {
            int yy = y + j;
            yy = yy < 0 ? -yy : (yy >= EM_H ? 2 * EM_H - 2 - yy : yy);
            for (int ii = -EG_KR; ii <= EG_KR; ii++)
              {
                int xx = x + ii;
                double v;
                int kidx = (j + EG_KR) * EG_KS + (ii + EG_KR);
                xx = xx < 0 ? -xx : (xx >= EM_W ? 2 * EM_W - 2 - xx : xx);
                v = norm[yy * EM_W + xx];
                acc_c += kc[kidx] * v;
                acc_s += ks[kidx] * v;
              }
          }
        gcos[i] = acc_c;
        gsin[i] = acc_s;
      }

  free (bank_cos);
  free (bank_sin);
  free (bank_th);
  return 1;
}

/* Compute identity residual orthogonal to the generic ridge wave:
 *   Local (Gaussian sigma=EG_ID_RESID_SIGMA, default 3.0) 2-pass sequential
 *   projection onto unit quadrature harmonics (cos k*phi, sin k*phi) for
 *   k = 1, 2, 3. Using sigma=3.0 (~half a ridge period on the 70x57 sensor)
 *   suppresses ridge-profile leakage under spatially varying contrast, period,
 *   or Gabor steering error without overfitting 2-3 px real skin pores and
 *   micro-texture.
 *   Reuses den_c = blur(c_k^2) across passes and uses den_s = 1 - den_c
 *   (since c_k^2 + s_k^2 = 1 for unit quadrature phasors). */
#ifndef EG_ID_RESID_SIGMA
#define EG_ID_RESID_SIGMA 3.0
#endif
static void
eg_id_compute_residual (EgScratch *S, EgIdFeat *f)
{
  double *num_c = S->a, *num_s = S->c;
  double *c1_buf = S->e, *s1_buf = S->coh;
  double *den_c_buf[3] = { S->img, S->ridge, S->energy };
  const double sigma = EG_ID_RESID_SIGMA;

  for (int i = 0; i < EM_N; i++)
    {
      double gc = f->gcos[i], gs = f->gsin[i];
      double amp = hypot (gc, gs) + 1e-6;

      c1_buf[i] = gc / amp;
      s1_buf[i] = gs / amp;
      f->resid[i] = S->norm[i];
    }

  for (int k = 1; k <= 3; k++)
    {
      double *dc = den_c_buf[k - 1];
      for (int i = 0; i < EM_N; i++)
        {
          double c1 = c1_buf[i], s1 = s1_buf[i], ck;
          if (k == 1)
            ck = c1;
          else if (k == 2)
            ck = c1 * c1 - s1 * s1;
          else
            ck = (c1 * c1 - s1 * s1) * c1 - (2.0 * c1 * s1) * s1;
          dc[i] = ck * ck;
        }
      eg_blur (dc, dc, sigma, S->tmp);
    }

  for (int pass = 0; pass < 2; pass++)
    {
      for (int k = 1; k <= 3; k++)
        {
          double *dc = den_c_buf[k - 1];

          for (int i = 0; i < EM_N; i++)
            {
              double c1 = c1_buf[i], s1 = s1_buf[i], ck, sk;
              if (k == 1)
                {
                  ck = c1;
                  sk = s1;
                }
              else if (k == 2)
                {
                  ck = c1 * c1 - s1 * s1;
                  sk = 2.0 * c1 * s1;
                }
              else
                {
                  double c2 = c1 * c1 - s1 * s1;
                  double s2 = 2.0 * c1 * s1;
                  ck = c2 * c1 - s2 * s1;
                  sk = s2 * c1 + c2 * s1;
                }

              num_c[i] = f->resid[i] * ck;
              num_s[i] = f->resid[i] * sk;
            }
          eg_blur (num_c, num_c, sigma, S->tmp);
          eg_blur (num_s, num_s, sigma, S->tmp);

          for (int i = 0; i < EM_N; i++)
            {
              double c1 = c1_buf[i], s1 = s1_buf[i], ck, sk, ds, ac, as;
              if (k == 1)
                {
                  ck = c1;
                  sk = s1;
                }
              else if (k == 2)
                {
                  ck = c1 * c1 - s1 * s1;
                  sk = 2.0 * c1 * s1;
                }
              else
                {
                  double c2 = c1 * c1 - s1 * s1;
                  double s2 = 2.0 * c1 * s1;
                  ck = c2 * c1 - s2 * s1;
                  sk = s2 * c1 + c2 * s1;
                }

              ds = 1.0 - dc[i];
              if (ds < 0.0)
                ds = 0.0;
              ac = num_c[i] / (dc[i] + 1e-3);
              as = num_s[i] / (ds + 1e-3);
              f->resid[i] -= ac * ck + as * sk;
            }
        }
    }
}

/* Larkin-Fletcher topological phase dislocations over interior 2x2 cells.
 * Aligns odd-filter sign across the 0/pi orientation branch cut so steering
 * flips do not fabricate dislocations. Deduplicates within 2.5 px. */
static void
eg_id_extract_sings (EgIdFeat *f)
{
  double sum_amp2 = 0.0;
  int n_sup = 0;
  double rms_amp, min_amp;

  f->nsings = 0;
  for (int i = 0; i < EM_N; i++)
    if (f->sup[i])
      {
        double gc = f->gcos[i], gs = f->gsin[i];
        sum_amp2 += gc * gc + gs * gs;
        n_sup++;
      }
  if (n_sup < 16)
    return;
  rms_amp = sqrt (sum_amp2 / n_sup);
  min_amp = EG_ID_SING_AMP_FRAC * rms_amp;
  if (min_amp <= 1e-6)
    return;

  for (int y = 1; y < EM_H - 2; y++)
    for (int x = 1; x < EM_W - 2; x++)
      {
        int corners[4] = {
          y * EM_W + x,
          y * EM_W + (x + 1),
          (y + 1) * EM_W + (x + 1),
          (y + 1) * EM_W + x
        };
        double th0 = f->steer[corners[0]];
        double phi[4];
        double amp_sum = 0.0;
        double wsum;
        int ok = 1;

        for (int k = 0; k < 4; k++)
          {
            int idx = corners[k];
            double gc, gs, amp;
            if (!f->sup[idx])
              {
                ok = 0;
                break;
              }
            gc = f->gcos[idx];
            gs = f->gsin[idx];
            amp = hypot (gc, gs);
            if (amp < min_amp)
              {
                ok = 0;
                break;
              }
            if (k > 0 && cos (f->steer[idx] - th0) < 0.0)
              gs = -gs;
            phi[k] = atan2 (gs, gc);
            amp_sum += amp;
          }
        if (!ok)
          continue;

        wsum = eg_id_wrap (phi[1] - phi[0])
               + eg_id_wrap (phi[2] - phi[1])
               + eg_id_wrap (phi[3] - phi[2])
               + eg_id_wrap (phi[0] - phi[3]);
        if (fabs (wsum) <= EG_ID_WIND_THRESH)
          continue;

        {
          double sx = x + 0.5;
          double sy = y + 0.5;
          double mean_amp = 0.25 * amp_sum;
          int sign = wsum > 0.0 ? 1 : -1;
          int merged = 0;

          for (int k = 0; k < f->nsings; k++)
            {
              double dx = f->sings[k].x - sx;
              double dy = f->sings[k].y - sy;
              if (dx * dx + dy * dy < EG_ID_SING_DEDUP_R2)
                {
                  if (mean_amp > f->sings[k].amp)
                    {
                      f->sings[k].x = sx;
                      f->sings[k].y = sy;
                      f->sings[k].sign = sign;
                      f->sings[k].ref_th = th0;
                      f->sings[k].amp = mean_amp;
                    }
                  merged = 1;
                  break;
                }
            }
          if (!merged && f->nsings < EG_ID_MAX_SINGS)
            {
              f->sings[f->nsings].x = sx;
              f->sings[f->nsings].y = sy;
              f->sings[f->nsings].sign = sign;
              f->sings[f->nsings].ref_th = th0;
              f->sings[f->nsings].amp = mean_amp;
              f->nsings++;
            }
        }
      }
}

static int
eg_id_extract_features (const uint8_t *raw, EgIdFeat *f)
{
  EgScratch *S = malloc (sizeof *S);
  double period, p20;
  int n_sup = 0;

  if (!S)
    return 0;
  if (!eg_id_feat_alloc (f))
    {
      free (S);
      return 0;
    }

  for (int i = 0; i < EM_N; i++)
    S->img[i] = (double) raw[i];
  eg_normalise (S);
  eg_orientation (S);
  period = eg_period (S->norm, S->ridge, S->a, S->b);

  /* Support mask: energy > p20, intentionally without coherence cut so
   * minutiae and dislocations stay inside the mask. */
  memcpy (S->b, S->energy, EM_N * sizeof (double));
  qsort (S->b, EM_N, sizeof (double), eg_cmp_double);
  {
    double pos = 0.2 * (EM_N - 1);
    int lo = (int) pos;
    p20 = S->b[lo] + (pos - lo) * (S->b[lo + 1] - S->b[lo]);
  }
  for (int i = 0; i < EM_N; i++)
    {
      f->sup[i] = S->energy[i] > p20 ? 1 : 0;
      n_sup += f->sup[i];
    }
  if (n_sup < 100)
    {
      free (S);
      eg_id_feat_free (f);
      return 0;
    }

  if (!eg_id_quad_gabor (S->norm, S->ridge, period, f->gcos, f->gsin, f->steer))
    {
      free (S);
      eg_id_feat_free (f);
      return 0;
    }

  eg_id_compute_residual (S, f);
  free (S);
  eg_id_extract_sings (f);
  return 1;
}

/* Pre-sample g_cos and support onto a 0.5-px grid at rotation angle th.
 * Uses the exact coordinate convention of eg_rotate():
 *   cx = (EM_W - 1) / 2.0, cy = (EM_H - 1) / 2.0
 *   sx = cx + (rx - cx) * cos(th) - (ry - cy) * sin(th)
 *   sy = cy + (rx - cx) * sin(th) + (ry - cy) * cos(th) */
static void
eg_id_presample_gcos (const EgIdFeat *fb, double th,
                      double *gcos_grid, uint8_t *sup_grid)
{
  const double cx = (EM_W - 1) / 2.0;
  const double cy = (EM_H - 1) / 2.0;
  const double ct = cos (th), st = sin (th);

  for (int gy = 0; gy < EG_ID_GH; gy++)
    {
      double uy = 0.5 * gy - cy;
      double sx_base = cx - uy * st;
      double sy_base = cy + uy * ct;
      int row = gy * EG_ID_GW;

      for (int gx = 0; gx < EG_ID_GW; gx++)
        {
          double ux = 0.5 * gx - cx;
          double sx = sx_base + ux * ct;
          double sy = sy_base + ux * st;
          int idx = row + gx;

          if (sx < 0.0 || sx > EM_W - 1 || sy < 0.0 || sy > EM_H - 1)
            {
              sup_grid[idx] = 0;
              gcos_grid[idx] = 0.0;
              continue;
            }
          if (eg_bilinear_u8 (fb->sup, sx, sy) > 0.6)
            {
              sup_grid[idx] = 1;
              gcos_grid[idx] = eg_bicubic (fb->gcos, sx, sy);
            }
          else
            {
              sup_grid[idx] = 0;
              gcos_grid[idx] = 0.0;
            }
        }
    }
}

/* Pre-sample resid_b at the winning rotation rot* only on valid support cells. */
static void
eg_id_presample_resid (const EgIdFeat *fb, double th,
                       const uint8_t *sup_grid, double *resid_grid)
{
  const double cx = (EM_W - 1) / 2.0;
  const double cy = (EM_H - 1) / 2.0;
  const double ct = cos (th), st = sin (th);

  for (int gy = 0; gy < EG_ID_GH; gy++)
    {
      double uy = 0.5 * gy - cy;
      double sx_base = cx - uy * st;
      double sy_base = cy + uy * ct;
      int row = gy * EG_ID_GW;

      for (int gx = 0; gx < EG_ID_GW; gx++)
        {
          int idx = row + gx;
          if (!sup_grid[idx])
            {
              resid_grid[idx] = 0.0;
              continue;
            }
          double ux = 0.5 * gx - cx;
          double sx = sx_base + ux * ct;
          double sy = sy_base + ux * st;
          resid_grid[idx] = eg_bicubic (fb->resid, sx, sy);
        }
    }
}

/* Whole-overlap NCC against a 0.5-px pre-sampled grid with shift (ix_s, iy_s). */
static double
eg_id_grid_ncc (const double *ai, const uint8_t *am,
                const double *bg, const uint8_t *bm,
                int ix_s, int iy_s, int min_overlap)
{
  double sa = 0.0, sb = 0.0, saa = 0.0, sbb = 0.0, sab = 0.0;
  double va, vb, cov;
  int n = 0;

  for (int y = 0; y < EM_H; y++)
    {
      int gy = 2 * y - iy_s;
      int arow, brow;

      if (gy < 0 || gy >= EG_ID_GH)
        continue;
      arow = y * EM_W;
      brow = gy * EG_ID_GW;
      for (int x = 0; x < EM_W; x++)
        {
          int gx = 2 * x - ix_s;
          int ia, ib;
          double a, b;

          if (gx < 0 || gx >= EG_ID_GW)
            continue;
          ia = arow + x;
          ib = brow + gx;
          if (!(am[ia] & bm[ib]))
            continue;
          a = ai[ia];
          b = bg[ib];
          sa += a;
          sb += b;
          saa += a * a;
          sbb += b * b;
          sab += a * b;
          n++;
        }
    }
  if (n < min_overlap)
    return -1.0;
  cov = sab - sa * sb / n;
  va = saa - sa * sa / n;
  vb = sbb - sb * sb / n;
  if (va <= 1e-12 || vb <= 1e-12)
    return -1.0;
  return cov / (sqrt (va * vb) + 1e-9);
}

/* Block-local NCC against a 0.5-px pre-sampled grid. */
static double
eg_id_block_ncc (const double *ai, const uint8_t *am,
                 const double *bg, const uint8_t *bm,
                 int x0, int y0, int ix_s, int iy_s, int min_valid)
{
  double sa = 0.0, sb = 0.0, saa = 0.0, sbb = 0.0, sab = 0.0;
  double va, vb, cov;
  int n = 0;

  for (int dy = 0; dy < EG_ID_BLK_SIZE; dy++)
    {
      int y = y0 + dy;
      int gy = 2 * y - iy_s;
      int arow, brow;

      if (gy < 0 || gy >= EG_ID_GH)
        continue;
      arow = y * EM_W;
      brow = gy * EG_ID_GW;
      for (int dx = 0; dx < EG_ID_BLK_SIZE; dx++)
        {
          int x = x0 + dx;
          int gx = 2 * x - ix_s;
          int ia, ib;
          double a, b;

          if (gx < 0 || gx >= EG_ID_GW)
            continue;
          ia = arow + x;
          ib = brow + gx;
          if (!(am[ia] & bm[ib]))
            continue;
          a = ai[ia];
          b = bg[ib];
          sa += a;
          sb += b;
          saa += a * a;
          sbb += b * b;
          sab += a * b;
          n++;
        }
    }
  if (n < min_valid)
    return -1.0;
  cov = sab - sa * sb / n;
  va = saa - sa * sa / n;
  vb = sbb - sb * sb / n;
  if (va <= 1e-12 || vb <= 1e-12)
    return -1.0;
  return cov / (sqrt (va * vb) + 1e-9);
}

static int
eg_id_in_overlap_interior (double sx, double sy,
                           const uint8_t *sup_a, const uint8_t *sup_grid,
                           int ix_base, int iy_base)
{
  int cx = (int) lround (sx);
  int cy = (int) lround (sy);

  if (cx < EG_ID_SING_MARGIN || cx >= EM_W - EG_ID_SING_MARGIN ||
      cy < EG_ID_SING_MARGIN || cy >= EM_H - EG_ID_SING_MARGIN)
    return 0;

  for (int dy = -EG_ID_SING_MARGIN; dy <= EG_ID_SING_MARGIN; dy++)
    {
      int y = cy + dy;
      int gy = 2 * y - iy_base;
      if (gy < 0 || gy >= EG_ID_GH)
        return 0;
      for (int dx = -EG_ID_SING_MARGIN; dx <= EG_ID_SING_MARGIN; dx++)
        {
          int x, gx;
          if (dx * dx + dy * dy > EG_ID_SING_MARGIN * EG_ID_SING_MARGIN)
            continue;
          x = cx + dx;
          gx = 2 * x - ix_base;
          if (gx < 0 || gx >= EG_ID_GW)
            return 0;
          if (!(sup_a[y * EM_W + x] & sup_grid[gy * EG_ID_GW + gx]))
            return 0;
        }
    }
  return 1;
}

/* Align probe singularity winding sign to template steering convention so
 * 0/pi branch-cut flips between frames do not invert topological charge. */
static inline int
eg_id_aligned_sign (double ref_th_a, double ref_th_b_in_a, int sign_b)
{
  return cos (ref_th_a - ref_th_b_in_a) < 0.0 ? -sign_b : sign_b;
}

static int
eg_id_match_sings (const EgIdFeat *fa, const EgIdFeat *fb,
                   double dx_star, double dy_star, double rot_rad,
                   const uint8_t *sup_grid, int ix_base, int iy_base,
                   double *out_f1)
{
  const double cx = (EM_W - 1) / 2.0;
  const double cy = (EM_H - 1) / 2.0;
  const double ct = cos (rot_rad), st = sin (rot_rad);
  int idx_a[EG_ID_MAX_SINGS];
  uint8_t used_a[EG_ID_MAX_SINGS];
  double px_b[EG_ID_MAX_SINGS], py_b[EG_ID_MAX_SINGS], th_b[EG_ID_MAX_SINGS];
  int sign_b[EG_ID_MAX_SINGS];
  int total_a = 0, total_b = 0, matched = 0;

  *out_f1 = 0.0;
  for (int i = 0; i < fa->nsings; i++)
    {
      if (eg_id_in_overlap_interior (fa->sings[i].x, fa->sings[i].y,
                                     fa->sup, sup_grid, ix_base, iy_base))
        {
          used_a[total_a] = 0;
          idx_a[total_a++] = i;
        }
    }

  /* Project probe singularities into template coordinates (inverse of
   * eg_rotate + (x - dx, y - dy)). */
  for (int j = 0; j < fb->nsings; j++)
    {
      double ux = fb->sings[j].x - cx;
      double uy = fb->sings[j].y - cy;
      double ax = cx + ux * ct + uy * st + dx_star;
      double ay = cy - ux * st + uy * ct + dy_star;

      if (eg_id_in_overlap_interior (ax, ay, fa->sup, sup_grid, ix_base, iy_base))
        {
          px_b[total_b] = ax;
          py_b[total_b] = ay;
          th_b[total_b] = fb->sings[j].ref_th - rot_rad;
          sign_b[total_b] = fb->sings[j].sign;
          total_b++;
        }
    }

  if (total_a + total_b == 0)
    return 0;

  /* Greedy 1-to-1 matching by nearest distance with identical topological sign. */
  for (int j = 0; j < total_b; j++)
    {
      int best_i = -1;
      double best_d2 = EG_ID_SING_MATCH_R2 + 1e-9;

      for (int k = 0; k < total_a; k++)
        {
          const EgIdSing *sa;
          int eff_sign;
          double dx, dy, d2;

          if (used_a[k])
            continue;
          sa = &fa->sings[idx_a[k]];
          eff_sign = eg_id_aligned_sign (sa->ref_th, th_b[j], sign_b[j]);
          if (sa->sign != eff_sign)
            continue;
          dx = sa->x - px_b[j];
          dy = sa->y - py_b[j];
          d2 = dx * dx + dy * dy;
          if (d2 <= EG_ID_SING_MATCH_R2 && d2 < best_d2)
            {
              best_d2 = d2;
              best_i = k;
            }
        }
      if (best_i >= 0)
        {
          used_a[best_i] = 1;
          matched++;
        }
    }

  *out_f1 = (2.0 * matched) / (double) (total_a + total_b);
  return matched;
}

/* Evaluate Step A (subpixel rigid refinement), Step B (block-elastic residual
 * NCC guided strictly by g_cos), singularity match, and EM_ID_GATE around one
 * candidate alignment (dx0, dy0, rot0_deg). When is_fallback is non-zero,
 * enforce best_ncc >= EM_FQ_GATE_FROM and disallow singularity-only Case 3. */
static int
eg_id_eval_alignment (const EgIdFeat *fa, const EgIdFeat *fb, EgIdWork *w,
                      int dx0, int dy0, double rot0_deg, int is_fallback)
{
  static const double dtheta[3] = { -1.25, 0.0, 1.25 };
  double best_ncc = -2.0;
  double best_rot_deg = rot0_deg;
  int best_hx = 0, best_hy = 0;
  int ix_base, iy_base;
  int n_blocks = 0;
  double resid_score;
  double sing_f1 = 0.0;
  int matched_sings;

  /* Step A: rigid subpixel refinement around (dx0, dy0, rot0_deg).
   * Fallback hypotheses come from rounded singularity-pair estimates, so
   * allow +-1.0 px (hx, hy in [-2, +2]) in half-pixel steps on the already
   * pre-sampled grid; primary alignment uses +-0.5 px. */
  {
    int hlim = is_fallback ? 2 : 1;
    for (int ti = 0; ti < 3; ti++)
      {
        double rot_deg = rot0_deg + dtheta[ti];
        double rot_rad = rot_deg * EG_PI / 180.0;
        int improved = 0;

        eg_id_presample_gcos (fb, rot_rad, w->gcos_cur, w->sup_cur);
        for (int hy = -hlim; hy <= hlim; hy++)
          for (int hx = -hlim; hx <= hlim; hx++)
            {
              int ix_s = 2 * dx0 + hx;
              int iy_s = 2 * dy0 + hy;
              double s = eg_id_grid_ncc (fa->gcos, fa->sup, w->gcos_cur, w->sup_cur,
                                         ix_s, iy_s, EG_MIN_OVERLAP);
              if (s > best_ncc)
                {
                  best_ncc = s;
                  best_rot_deg = rot_deg;
                  best_hx = hx;
                  best_hy = hy;
                  improved = 1;
                }
            }
        if (improved)
          {
            double *tg = w->gcos_best;
            uint8_t *ts = w->sup_best;
            w->gcos_best = w->gcos_cur;
            w->gcos_cur = tg;
            w->sup_best = w->sup_cur;
            w->sup_cur = ts;
          }
      }
  }

  if (best_ncc <= -1.0)
    return 0;
  if (is_fallback && best_ncc < EM_FQ_GATE_FROM)
    return 0;

  ix_base = 2 * dx0 + best_hx;
  iy_base = 2 * dy0 + best_hy;

  /* Sample resid_b once at rot* onto the same 0.5-px grid. */
  eg_id_presample_resid (fb, best_rot_deg * EG_PI / 180.0, w->sup_best, w->resid_grid);

  /* Step B: elastic micro-alignment per 16x16 block (step 8 px),
   * guided strictly by g_cos and scored on resid. */
  for (int y0 = 0; y0 <= EM_H - EG_ID_BLK_SIZE; y0 += EG_ID_BLK_STEP)
    for (int x0 = 0; x0 <= EM_W - EG_ID_BLK_SIZE; x0 += EG_ID_BLK_STEP)
      {
        int best_ox = 0, best_oy = 0;
        double best_gncc = -2.0;
        double rb;
        int cnt = 0;

        for (int dy = 0; dy < EG_ID_BLK_SIZE; dy++)
          {
            int y = y0 + dy;
            int gy = 2 * y - iy_base;
            if (gy < 0 || gy >= EG_ID_GH)
              continue;
            for (int dx = 0; dx < EG_ID_BLK_SIZE; dx++)
              {
                int x = x0 + dx;
                int gx = 2 * x - ix_base;
                if (gx < 0 || gx >= EG_ID_GW)
                  continue;
                if (fa->sup[y * EM_W + x] & w->sup_best[gy * EG_ID_GW + gx])
                  cnt++;
              }
          }
        if (cnt < EG_ID_BLK_MIN_VALID)
          continue;

        for (int oy = -3; oy <= 3; oy++)
          for (int ox = -3; ox <= 3; ox++)
            {
              double gncc = eg_id_block_ncc (fa->gcos, fa->sup, w->gcos_best, w->sup_best,
                                             x0, y0, ix_base + ox, iy_base + oy,
                                             EG_ID_BLK_MIN_VALID);
              if (gncc > best_gncc)
                {
                  best_gncc = gncc;
                  best_ox = ox;
                  best_oy = oy;
                }
            }
        if (best_gncc <= -1.0)
          continue;

        rb = eg_id_block_ncc (fa->resid, fa->sup, w->resid_grid, w->sup_best,
                              x0, y0, ix_base + best_ox, iy_base + best_oy,
                              EG_ID_BLK_MIN_VALID);
        if (rb > -1.0 && n_blocks < EG_ID_MAX_BLKS)
          w->block_resids[n_blocks++] = rb;
      }

  if (n_blocks < EM_ID_MIN_BLOCKS)
    return 0;

  qsort (w->block_resids, (size_t) n_blocks, sizeof (double), eg_cmp_double);
  if (n_blocks & 1)
    resid_score = w->block_resids[n_blocks / 2];
  else
    resid_score = 0.5 * (w->block_resids[n_blocks / 2 - 1] + w->block_resids[n_blocks / 2]);

  matched_sings = eg_id_match_sings (fa, fb,
                                     dx0 + 0.5 * best_hx,
                                     dy0 + 0.5 * best_hy,
                                     best_rot_deg * EG_PI / 180.0,
                                     w->sup_best, ix_base, iy_base, &sing_f1);

  if (resid_score >= EM_ID_RESID_STRONG)
    return 1;
  if (resid_score >= EM_ID_RESID_SOFT &&
      matched_sings >= EM_ID_SING_SOFT_MIN &&
      sing_f1 >= EM_ID_SING_SOFT_F1)
    return 1;
  if (!is_fallback &&
      matched_sings >= EM_ID_SING_STRONG_MIN &&
      sing_f1 >= EM_ID_SING_STRONG_F1 &&
      resid_score >= EM_ID_RESID_FLOOR)
    return 1;
  return 0;
}

/* Select up to EG_ID_FB_MAX_SINGS singularity indices with highest loop amp. */
static int
eg_id_select_top_sings (const EgIdFeat *f, int *out_idx)
{
  int n = 0;

  for (int i = 0; i < f->nsings; i++)
    {
      double amp = f->sings[i].amp;
      if (n < EG_ID_FB_MAX_SINGS)
        {
          int pos = n++;
          while (pos > 0 && f->sings[out_idx[pos - 1]].amp < amp)
            {
              out_idx[pos] = out_idx[pos - 1];
              pos--;
            }
          out_idx[pos] = i;
        }
      else if (amp > f->sings[out_idx[EG_ID_FB_MAX_SINGS - 1]].amp)
        {
          int pos = EG_ID_FB_MAX_SINGS - 1;
          while (pos > 0 && f->sings[out_idx[pos - 1]].amp < amp)
            {
              out_idx[pos] = out_idx[pos - 1];
              pos--;
            }
          out_idx[pos] = i;
        }
    }
  return n;
}

/* Fallback hypotheses generated from pairs of top-quality phase dislocations
 * when elastic warp causes a spurious periodic ridge alias to outscore the
 * true alignment. Only called when the primary alignment fails EM_ID_GATE. */
static int
eg_id_try_sing_hypotheses (const EgIdFeat *fa, const EgIdFeat *fb, EgIdWork *w,
                           int skip_dx, int skip_dy, double skip_rot_deg)
{
  const double cx = (EM_W - 1) / 2.0;
  const double cy = (EM_H - 1) / 2.0;
  const double max_rot = EG_ROT_MAX + EG_ID_FB_ROT_MARGIN;
  int top_a[EG_ID_FB_MAX_SINGS], top_b[EG_ID_FB_MAX_SINGS];
  int na, nb;
  EgIdHyp hyps[EG_ID_MAX_HYP];
  int nhyp = 0;

  if (fa->nsings < 2 || fb->nsings < 2)
    return 0;

  na = eg_id_select_top_sings (fa, top_a);
  nb = eg_id_select_top_sings (fb, top_b);

  for (int ti = 0; ti < na; ti++)
    for (int tk = ti + 1; tk < na; tk++)
      {
        const EgIdSing *sai = &fa->sings[top_a[ti]];
        const EgIdSing *sak = &fa->sings[top_a[tk]];
        double dax = sak->x - sai->x;
        double day = sak->y - sai->y;
        double da = hypot (dax, day);
        double ang_a;

        if (da < EG_ID_FB_PAIR_MIN_DIST)
          continue;
        ang_a = atan2 (day, dax);

        for (int tj = 0; tj < nb; tj++)
          for (int tl = 0; tl < nb; tl++)
            {
              const EgIdSing *sbj, *sbl;
              double dbx, dby, db, rot_rad, rot_deg, ct, st;
              double ux, uy, dx_d, dy_d;
              int dx_i, dy_i, s_i, s_k, votes = 0, dup = 0;

              if (tj == tl)
                continue;
              sbj = &fb->sings[top_b[tj]];
              sbl = &fb->sings[top_b[tl]];
              dbx = sbl->x - sbj->x;
              dby = sbl->y - sbj->y;
              db = hypot (dbx, dby);
              if (fabs (da - db) > EG_ID_FB_DIST_TOL)
                continue;

              rot_rad = eg_id_wrap (atan2 (dby, dbx) - ang_a);
              rot_deg = rot_rad * 180.0 / EG_PI;
              if (fabs (rot_deg) > max_rot)
                continue;

              s_i = eg_id_aligned_sign (sai->ref_th, sbj->ref_th - rot_rad, sbj->sign);
              s_k = eg_id_aligned_sign (sak->ref_th, sbl->ref_th - rot_rad, sbl->sign);
              if (sai->sign != s_i || sak->sign != s_k)
                continue;

              ct = cos (rot_rad);
              st = sin (rot_rad);
              /* Anchor shift at the pair midpoint to halve elastic warp bias
               * and make hypotheses independent of endpoint ordering. */
              ux = 0.5 * (sbj->x + sbl->x) - cx;
              uy = 0.5 * (sbj->y + sbl->y) - cy;
              dx_d = 0.5 * (sai->x + sak->x) - (cx + ux * ct + uy * st);
              dy_d = 0.5 * (sai->y + sak->y) - (cy - ux * st + uy * ct);
              dx_i = (int) lround (dx_d);
              dy_i = (int) lround (dy_d);
              if (abs (dx_i) > EG_SRCH || abs (dy_i) > EG_SRCH)
                continue;
              if (abs (dx_i - skip_dx) <= 1 && abs (dy_i - skip_dy) <= 1 &&
                  fabs (rot_deg - skip_rot_deg) <= 2.0)
                continue;

              for (int m = 0; m < nhyp; m++)
                if (abs (hyps[m].dx - dx_i) <= 2 && abs (hyps[m].dy - dy_i) <= 2 &&
                    fabs (hyps[m].rot_deg - rot_deg) <= 2.5)
                  {
                    dup = 1;
                    break;
                  }
              if (dup)
                continue;

              for (int bj = 0; bj < nb; bj++)
                {
                  const EgIdSing *sb = &fb->sings[top_b[bj]];
                  double bux = sb->x - cx;
                  double buy = sb->y - cy;
                  double pax = cx + bux * ct + buy * st + dx_d;
                  double pay = cy - bux * st + buy * ct + dy_d;
                  for (int ai = 0; ai < na; ai++)
                    {
                      const EgIdSing *sa = &fa->sings[top_a[ai]];
                      int bs = eg_id_aligned_sign (sa->ref_th, sb->ref_th - rot_rad, sb->sign);
                      double ex = sa->x - pax;
                      double ey = sa->y - pay;
                      if (sa->sign == bs && ex * ex + ey * ey <= EG_ID_SING_MATCH_R2)
                        {
                          votes++;
                          break;
                        }
                    }
                }

              if (nhyp < EG_ID_MAX_HYP)
                {
                  hyps[nhyp].dx = dx_i;
                  hyps[nhyp].dy = dy_i;
                  hyps[nhyp].rot_deg = rot_deg;
                  hyps[nhyp].votes = votes;
                  nhyp++;
                }
              else
                {
                  int min_idx = 0;
                  for (int m = 1; m < EG_ID_MAX_HYP; m++)
                    if (hyps[m].votes < hyps[min_idx].votes)
                      min_idx = m;
                  if (votes > hyps[min_idx].votes)
                    {
                      hyps[min_idx].dx = dx_i;
                      hyps[min_idx].dy = dy_i;
                      hyps[min_idx].rot_deg = rot_deg;
                      hyps[min_idx].votes = votes;
                    }
                }
            }
      }

  /* Sort surviving hypotheses by descending vote count before evaluating. */
  for (int i = 0; i < nhyp; i++)
    for (int j = i + 1; j < nhyp; j++)
      if (hyps[j].votes > hyps[i].votes)
        {
          EgIdHyp tmp = hyps[i];
          hyps[i] = hyps[j];
          hyps[j] = tmp;
        }

  for (int m = 0; m < nhyp; m++)
    if (eg_id_eval_alignment (fa, fb, w, hyps[m].dx, hyps[m].dy, hyps[m].rot_deg, 1))
      return 1;
  return 0;
}

/* Returns 1 if the pair passes identity verification, 0 to reject. */
static int
eg_identity_check (const uint8_t *raw_a, const uint8_t *raw_b,
                   const EmMatchInfo *info)
{
  EgIdFeat fa, fb;
  EgIdWork w;
  int pass = 0;

  memset (&fa, 0, sizeof fa);
  memset (&fb, 0, sizeof fb);
  memset (&w, 0, sizeof w);

  if (!eg_id_extract_features (raw_a, &fa) ||
      !eg_id_extract_features (raw_b, &fb) ||
      !eg_id_work_alloc (&w))
    goto cleanup;

  pass = eg_id_eval_alignment (&fa, &fb, &w, info->dx, info->dy, info->rot_deg, 0);
  if (!pass)
    pass = eg_id_try_sing_hypotheses (&fa, &fb, &w,
                                      info->dx, info->dy, info->rot_deg);

cleanup:
  eg_id_work_free (&w);
  eg_id_feat_free (&fb);
  eg_id_feat_free (&fa);
  return pass;
}
