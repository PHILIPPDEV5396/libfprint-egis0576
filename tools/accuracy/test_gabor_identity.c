/*
 * test_gabor_identity.c -- deterministic unit test suite for em_match_raw()
 * and clean-room identity verification (fine residual + phase dislocations).
 *
 * Copyright (C) 2026 libfprint-egis0576 contributors
 *
 * Pure C99 + libm, zero hardware dependency, 100% clean-room synthetic data.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by the
 * Free Software Foundation; either version 2.1 of the License, or (at your
 * option) any later version.
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "egis_engine.h"
#include "egis_match.h"
#include "egis_match_check.h"

#define T_PI 3.14159265358979323846
#define T_MAX_DISLOC 8
#define T_MAX_PORES 48
#define T_MAX_BLOBS 24
#define T_PERF_ITERS 40
#define T_MAX_AVG_MS 10.0

/* ---- Deterministic PRNG (SplitMix64) ----------------------------------- */
typedef struct
{
  uint64_t state;
} Prng;

static void
prng_seed (Prng *p, uint64_t seed)
{
  p->state = seed ? seed : 0x9e3779b97f4a7c15ULL;
}

static uint64_t
prng_u64 (Prng *p)
{
  uint64_t z = (p->state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

static double
prng_uniform (Prng *p)
{
  return (double) (prng_u64 (p) >> 11) * (1.0 / 9007199254740992.0);
}

static double
prng_normal (Prng *p)
{
  double u1 = prng_uniform (p);
  double u2 = prng_uniform (p);
  if (u1 < 1e-12)
    u1 = 1e-12;
  return sqrt (-2.0 * log (u1)) * cos (2.0 * T_PI * u2);
}

/* ---- Synthetic fingerprint model ----------------------------------------- */
typedef struct
{
  double x;
  double y;
  int    sign; /* +1 or -1 phase winding */
} Disloc;

typedef struct
{
  double x;
  double y;
  double sigma;
  double depth;
} Pore;

typedef struct
{
  double x;
  double y;
  double sigma;
  double amp;
} MicroBlob;

typedef struct
{
  int       ndisloc;
  Disloc    disloc[T_MAX_DISLOC];
  int       npores;
  Pore      pores[T_MAX_PORES];
  int       nblobs;
  MicroBlob blobs[T_MAX_BLOBS];
  int       flow_only;      /* 1 = pure fundamental cos(phase), no fine detail */
  double    width_harm;     /* 2nd harmonic amplitude for ridge-width shaping  */
  double    ridge_amp;      /* primary ridge amplitude (gray levels)           */
  double    base_level;     /* DC intensity level                              */
  double    base_theta;     /* global orientation angle (rad)                  */
  double    period;         /* nominal ridge period (px)                       */
} FingerSpec;

typedef struct
{
  double dx;
  double dy;
  double rot_deg;
  double elastic_amp;       /* smooth elastic warp amplitude (px)              */
  double noise_sd;          /* additive white Gaussian noise (gray levels)     */
  uint64_t noise_seed;
} WarpSpec;

static uint8_t
clamp_u8 (double v)
{
  if (v < 0.0)
    return 0;
  if (v > 255.0)
    return 255;
  return (uint8_t) lround (v);
}

/* Smooth base phase field with realistic curvature and spatially varying
 * ridge period centered near spec->period (passes EM_FQ period check). */
static double
base_phase (const FingerSpec *s, double x, double y)
{
  double cx = 0.5 * (EM_W - 1);
  double cy = 0.5 * (EM_H - 1);
  double u = x - cx;
  double v = y - cy;
  double ct = cos (s->base_theta);
  double st = sin (s->base_theta);
  double ur = u * ct + v * st;
  double vr = -u * st + v * ct;
  double warped = ur
                  + 0.0045 * vr * vr
                  + 1.65 * sin (ur / 11.0)
                  + 0.55 * sin (vr / 14.0) * cos (ur / 18.0);
  return (2.0 * T_PI / s->period) * warped;
}

static double
sample_finger (const FingerSpec *s, double x, double y)
{
  double phi = base_phase (s, x, y);
  double ridge;
  double val;

  if (!s->flow_only)
    {
      for (int k = 0; k < s->ndisloc; k++)
        phi += (double) s->disloc[k].sign
               * atan2 (y - s->disloc[k].y, x - s->disloc[k].x);
    }

  ridge = cos (phi);
  if (!s->flow_only)
    ridge += s->width_harm * cos (2.0 * phi) + 0.06 * sin (3.0 * phi);

  val = s->base_level + s->ridge_amp * ridge;

  if (!s->flow_only)
    {
      /* Pores: localized Gaussian notches punched into ridges */
      double ridge_env = 0.5 * (cos (phi) + 1.0);
      for (int k = 0; k < s->npores; k++)
        {
          double dx = x - s->pores[k].x;
          double dy = y - s->pores[k].y;
          double r2 = dx * dx + dy * dy;
          double s2 = s->pores[k].sigma * s->pores[k].sigma;
          if (r2 < 9.0 * s2)
            val -= s->pores[k].depth * exp (-r2 / (2.0 * s2)) * (0.35 + 0.65 * ridge_env);
        }

      /* Fine isotropic skin micro-texture orthogonal to the ridge flow */
      for (int k = 0; k < s->nblobs; k++)
        {
          double dx = x - s->blobs[k].x;
          double dy = y - s->blobs[k].y;
          double r2 = dx * dx + dy * dy;
          double s2 = s->blobs[k].sigma * s->blobs[k].sigma;
          if (r2 < 9.0 * s2)
            val += s->blobs[k].amp * exp (-r2 / (2.0 * s2));
        }
    }

  return val;
}

static void
render_finger (const FingerSpec *s, const WarpSpec *w, uint8_t *out)
{
  double cx = 0.5 * (EM_W - 1);
  double cy = 0.5 * (EM_H - 1);
  /* Inverse of eg_rotate(probe, rot_deg) + shift(dx, dy) so that matching
   * (template, probe) aligns cleanly at (dx, dy, rot_deg). */
  double th_inv = -w->rot_deg * T_PI / 180.0;
  double ct = cos (th_inv);
  double st = sin (th_inv);
  Prng p;

  prng_seed (&p, w->noise_seed);

  for (int y = 0; y < EM_H; y++)
    {
      for (int x = 0; x < EM_W; x++)
        {
          double rx = x - cx;
          double ry = y - cy;
          double sx = cx + rx * ct - ry * st + w->dx;
          double sy = cy + rx * st + ry * ct + w->dy;

          if (w->elastic_amp > 0.0)
            {
              sx += w->elastic_amp * sin (2.0 * T_PI * y / 52.0 + 0.4)
                    * cos (2.0 * T_PI * x / 68.0 - 0.3);
              sy += w->elastic_amp * cos (2.0 * T_PI * x / 56.0 + 0.2)
                    * sin (2.0 * T_PI * y / 60.0 + 0.6);
            }

          double v = sample_finger (s, sx, sy);
          if (w->noise_sd > 0.0)
            v += w->noise_sd * prng_normal (&p);
          out[y * EM_W + x] = clamp_u8 (v);
        }
    }
}

static void
populate_fine_detail (FingerSpec *s, uint64_t seed)
{
  Prng p;
  prng_seed (&p, seed);

  s->npores = 40;
  for (int k = 0; k < s->npores; k++)
    {
      s->pores[k].x = 6.0 + prng_uniform (&p) * (EM_W - 12.0);
      s->pores[k].y = 6.0 + prng_uniform (&p) * (EM_H - 12.0);
      s->pores[k].sigma = 0.85 + prng_uniform (&p) * 0.45;
      s->pores[k].depth = 26.0 + prng_uniform (&p) * 20.0;
    }

  s->nblobs = 24;
  for (int k = 0; k < s->nblobs; k++)
    {
      s->blobs[k].x = 5.0 + prng_uniform (&p) * (EM_W - 10.0);
      s->blobs[k].y = 5.0 + prng_uniform (&p) * (EM_H - 10.0);
      s->blobs[k].sigma = 1.2 + prng_uniform (&p) * 0.9;
      s->blobs[k].amp = (k & 1 ? 1.0 : -1.0) * (12.0 + prng_uniform (&p) * 10.0);
    }
}

static void
init_base_finger (FingerSpec *s)
{
  memset (s, 0, sizeof *s);
  s->base_level = 128.0;
  s->ridge_amp = 46.0;
  s->width_harm = 0.16;
  s->base_theta = 0.28;
  s->period = 6.0;
}

/* Genuine finger A: two real dipole pairs (4 topological singularities) */
static void
make_finger_a (FingerSpec *s)
{
  init_base_finger (s);
  s->ndisloc = 4;
  s->disloc[0] = (Disloc) { 21.5, 19.5, +1 };
  s->disloc[1] = (Disloc) { 26.8, 21.2, -1 };
  s->disloc[2] = (Disloc) { 44.5, 36.5, +1 };
  s->disloc[3] = (Disloc) { 49.6, 38.2, -1 };
  populate_fine_detail (s, 0xA11CE5EED1234567ULL);
}

/* Impostor finger B: exact same orientation field & nominal period as A,
 * but distinct phase dislocations, pores, and ridge micro-texture. */
static void
make_finger_impostor (FingerSpec *s)
{
  init_base_finger (s);
  s->ndisloc = 4;
  s->disloc[0] = (Disloc) { 18.2, 37.8, -1 };
  s->disloc[1] = (Disloc) { 23.4, 39.5, +1 };
  s->disloc[2] = (Disloc) { 47.0, 17.5, -1 };
  s->disloc[3] = (Disloc) { 52.3, 19.0, +1 };
  populate_fine_detail (s, 0xBADC0FFEEDEBAD01ULL);
}

/* Flow-only reconstruction of finger A: identical base orientation and
 * period map, zero pores, zero micro-texture, zero dislocations. */
static void
make_finger_flow_only (FingerSpec *s)
{
  init_base_finger (s);
  s->flow_only = 1;
}

/* ---- Synthetic artefact generators --------------------------------------- */
static void
render_pure_sine (uint8_t *out)
{
  double th = 0.28;
  double ct = cos (th);
  double st = sin (th);
  for (int y = 0; y < EM_H; y++)
    for (int x = 0; x < EM_W; x++)
      {
        double u = x * ct + y * st;
        double v = 128.0 + 48.0 * cos (2.0 * T_PI * u / 6.0);
        out[y * EM_W + x] = clamp_u8 (v);
      }
}

static void
render_filtered_noise (uint8_t *out)
{
  double raw[EM_N];
  Prng p;
  prng_seed (&p, 0x123456789ABCDEF0ULL);
  for (int i = 0; i < EM_N; i++)
    raw[i] = prng_normal (&p);

  /* Light 7x7 directional bandpass approximating ridge frequency */
  double ct = cos (0.28);
  double st = sin (0.28);
  for (int y = 0; y < EM_H; y++)
    for (int x = 0; x < EM_W; x++)
      {
        double acc = 0.0;
        for (int j = -3; j <= 3; j++)
          {
            int yy = y + j;
            if (yy < 0)
              yy = -yy;
            if (yy >= EM_H)
              yy = 2 * EM_H - 2 - yy;
            for (int i = -3; i <= 3; i++)
              {
                int xx = x + i;
                if (xx < 0)
                  xx = -xx;
                if (xx >= EM_W)
                  xx = 2 * EM_W - 2 - xx;
                double xr = i * ct + j * st;
                double yr = -i * st + j * ct;
                double k = exp (-(xr * xr + yr * yr) / 8.0)
                           * cos (2.0 * T_PI * xr / 6.0);
                acc += k * raw[yy * EM_W + xx];
              }
          }
        out[y * EM_W + x] = clamp_u8 (128.0 + 28.0 * acc);
      }
}

static void
render_smooth_gradient (uint8_t *out)
{
  for (int y = 0; y < EM_H; y++)
    for (int x = 0; x < EM_W; x++)
      out[y * EM_W + x] = clamp_u8 (60.0 + 1.8 * x + 1.4 * y);
}

/* Harmonic ridge-profile attack generator (2nd + 3rd harmonics with spatially
 * varying ridge contrast and period). Reproduces local harmonic leakage when
 * harmonics are only removed globally. */
static void
render_harmonic_attack (const FingerSpec *s, double h2c, double h2s,
                        double h3c, double h3s, double contrast_mod,
                        double noise_sd, uint64_t seed, uint8_t *out)
{
  Prng p;
  prng_seed (&p, seed);

  for (int y = 0; y < EM_H; y++)
    {
      for (int x = 0; x < EM_W; x++)
        {
          double phi = base_phase (s, (double) x, (double) y);
          double ridge, amp_mod, val;

          if (!s->flow_only)
            {
              for (int k = 0; k < s->ndisloc; k++)
                phi += (double) s->disloc[k].sign
                       * atan2 ((double) y - s->disloc[k].y,
                                (double) x - s->disloc[k].x);
            }

          ridge = cos (phi)
                  + h2c * cos (2.0 * phi) + h2s * sin (2.0 * phi)
                  + h3c * cos (3.0 * phi) + h3s * sin (3.0 * phi);

          /* Smooth spatial contrast/period envelope across the patch */
          amp_mod = 1.0 + contrast_mod
                    * sin (2.0 * T_PI * (double) x / (double) EM_W)
                    * cos (2.0 * T_PI * (double) y / (double) EM_H);
          val = s->base_level + s->ridge_amp * amp_mod * ridge;

          if (!s->flow_only)
            {
              double ridge_env = 0.5 * (cos (phi) + 1.0);
              for (int k = 0; k < s->npores; k++)
                {
                  double dx = (double) x - s->pores[k].x;
                  double dy = (double) y - s->pores[k].y;
                  double r2 = dx * dx + dy * dy;
                  double s2 = s->pores[k].sigma * s->pores[k].sigma;
                  if (r2 < 9.0 * s2)
                    val -= s->pores[k].depth * exp (-r2 / (2.0 * s2))
                           * (0.35 + 0.65 * ridge_env);
                }
              for (int k = 0; k < s->nblobs; k++)
                {
                  double dx = (double) x - s->blobs[k].x;
                  double dy = (double) y - s->blobs[k].y;
                  double r2 = dx * dx + dy * dy;
                  double s2 = s->blobs[k].sigma * s->blobs[k].sigma;
                  if (r2 < 9.0 * s2)
                    val += s->blobs[k].amp * exp (-r2 / (2.0 * s2));
                }
            }

          if (noise_sd > 0.0)
            val += noise_sd * prng_normal (&p);
          out[y * EM_W + x] = clamp_u8 (val);
        }
    }
}

/* ---- Timing helper ------------------------------------------------------- */
static double
now_ms (void)
{
  struct timespec ts;
  clock_gettime (CLOCK_MONOTONIC, &ts);
  return (double) ts.tv_sec * 1000.0 + (double) ts.tv_nsec * 1e-6;
}

/* ---- Test runner --------------------------------------------------------- */
int
main (void)
{
  FingerSpec fa, fb, fflow;
  uint8_t raw_tmpl[EM_N];
  uint8_t raw_gen_rigid[EM_N];
  uint8_t raw_gen_elastic[EM_N];
  uint8_t raw_impostor[EM_N];
  uint8_t raw_flow[EM_N];
  uint8_t raw_sine[EM_N];
  uint8_t raw_noise[EM_N];
  uint8_t raw_grad[EM_N];

  EmFrame tmpl, f_gen_rigid, f_gen_elastic, f_impostor, f_flow;
  EmFrame f_sine, f_noise, f_grad;

  WarpSpec w_tmpl = { 0.0, 0.0, 0.0, 0.0, 1.5, 1001ULL };
  WarpSpec w_rigid = { 6.0, -4.0, 5.0, 0.0, 4.0, 2002ULL };
  WarpSpec w_elastic = { 0.0, 0.0, 1.25, 1.2, 4.0, 3003ULL };
  WarpSpec w_impostor = { 0.0, 0.0, 0.0, 0.0, 2.5, 4004ULL };
  WarpSpec w_flow = { 0.0, 0.0, 0.0, 0.0, 0.0, 5005ULL };

  int passed = 0;
  int total = 8;

  make_finger_a (&fa);
  make_finger_impostor (&fb);
  make_finger_flow_only (&fflow);

  render_finger (&fa, &w_tmpl, raw_tmpl);
  render_finger (&fa, &w_rigid, raw_gen_rigid);
  render_finger (&fa, &w_elastic, raw_gen_elastic);
  render_finger (&fb, &w_impostor, raw_impostor);
  render_finger (&fflow, &w_flow, raw_flow);
  render_pure_sine (raw_sine);
  render_filtered_noise (raw_noise);
  render_smooth_gradient (raw_grad);

  em_frame_compute (raw_tmpl, &tmpl);
  em_frame_compute (raw_gen_rigid, &f_gen_rigid);
  em_frame_compute (raw_gen_elastic, &f_gen_elastic);
  em_frame_compute (raw_impostor, &f_impostor);
  em_frame_compute (raw_flow, &f_flow);
  em_frame_compute (raw_sine, &f_sine);
  em_frame_compute (raw_noise, &f_noise);
  em_frame_compute (raw_grad, &f_grad);

  printf ("=== gabor identity verification suite (EM_ID_ENABLE=%d) ===\n", EM_ID_ENABLE);
  printf ("%-36s %9s %9s %8s\n", "Test case", "raw", "classic", "Result");
  printf ("--------------------------------------------------------------------\n");

  /* 1. Genuine rigid (+6, -4 px, +5 deg, noise) -> ACCEPT (>= 0.70) */
  {
    double s_raw = em_match_raw (&tmpl, &f_gen_rigid, raw_tmpl, raw_gen_rigid);
    double s_cls = em_match (&tmpl, &f_gen_rigid);
    int ok = (s_raw >= EM_FQ_GATE_FROM);
    printf ("%-36s %9.4f %9.4f %8s\n", "1. Genuine rigid (+6,-4,+5deg)",
            s_raw, s_cls, ok ? "PASS" : "FAIL");
    if (ok)
      passed++;
  }

  /* 2. Genuine elastic + worst angular quantization (+1.25 deg, +-1.2 px) -> ACCEPT */
  {
    double s_raw = em_match_raw (&tmpl, &f_gen_elastic, raw_tmpl, raw_gen_elastic);
    double s_cls = em_match (&tmpl, &f_gen_elastic);
    int ok = (s_raw >= EM_FQ_GATE_FROM);
    printf ("%-36s %9.4f %9.4f %8s\n", "2. Genuine elastic (+1.25deg,+-1.2)",
            s_raw, s_cls, ok ? "PASS" : "FAIL");
    if (ok)
      passed++;
  }

  /* 3. Impostor same flow & period, distinct pores/dislocations -> REJECT (0.0)
   *    AND classic em_match() must reproduce the false accept (>= 0.70). */
  {
    double s_raw = em_match_raw (&tmpl, &f_impostor, raw_tmpl, raw_impostor);
    double s_cls = em_match (&tmpl, &f_impostor);
    int ok = (s_cls >= EM_FQ_GATE_FROM && fabs (s_raw - EM_ID_REJECT) < 1e-9);
    printf ("%-36s %9.4f %9.4f %8s\n", "3. Impostor same flow/period",
            s_raw, s_cls, ok ? "PASS" : "FAIL");
    if (ok)
      passed++;
  }

  /* 4. Flow-only reconstruction (0 pores, 0 dislocations) -> REJECT (0.0)
   *    AND classic em_match() must reproduce the false accept (>= 0.70). */
  {
    double s_raw = em_match_raw (&tmpl, &f_flow, raw_tmpl, raw_flow);
    double s_cls = em_match (&tmpl, &f_flow);
    int ok = (s_cls >= EM_FQ_GATE_FROM && fabs (s_raw - EM_ID_REJECT) < 1e-9);
    printf ("%-36s %9.4f %9.4f %8s\n", "4. Flow-only reconstruction",
            s_raw, s_cls, ok ? "PASS" : "FAIL");
    if (ok)
      passed++;
  }

  /* 5. Synthetic artefacts (pure sine, filtered noise, smooth gradient) -> REJECT */
  {
    double s_sine = em_match_raw (&tmpl, &f_sine, raw_tmpl, raw_sine);
    double s_noise = em_match_raw (&tmpl, &f_noise, raw_tmpl, raw_noise);
    double s_grad = em_match_raw (&tmpl, &f_grad, raw_tmpl, raw_grad);
    double worst = s_sine;
    if (s_noise > worst)
      worst = s_noise;
    if (s_grad > worst)
      worst = s_grad;
    int ok = (s_sine < EM_FQ_GATE_FROM &&
              s_noise < EM_FQ_GATE_FROM &&
              s_grad < EM_FQ_GATE_FROM);
    printf ("%-36s %9.4f %9s %8s\n", "5. Artefacts (sine/noise/grad)",
            worst, "-", ok ? "PASS" : "FAIL");
    printf ("   detail: sine=%.4f noise=%.4f grad=%.4f (cov=%.2f/%.2f/%.2f)\n",
            s_sine, s_noise, s_grad,
            f_sine.coverage, f_noise.coverage, f_grad.coverage);
    if (ok)
      passed++;
  }

  /* 6. Identity-check latency budget: incremental delta < 10 ms/call in -O3 */
  {
    double acc_cls = 0.0;
    double acc_raw = 0.0;
    /* Warm-up */
    acc_cls += em_match (&tmpl, &f_gen_rigid);
    acc_raw += em_match_raw (&tmpl, &f_gen_rigid, raw_tmpl, raw_gen_rigid);

    double t0 = now_ms ();
    for (int i = 0; i < T_PERF_ITERS; i++)
      acc_cls += em_match (&tmpl, &f_gen_rigid);
    double avg_cls_ms = (now_ms () - t0) / T_PERF_ITERS;

    t0 = now_ms ();
    for (int i = 0; i < T_PERF_ITERS; i++)
      acc_raw += em_match_raw (&tmpl, &f_gen_rigid, raw_tmpl, raw_gen_rigid);
    double avg_raw_ms = (now_ms () - t0) / T_PERF_ITERS;

    double delta_ms = avg_raw_ms - avg_cls_ms;
    int ok = (delta_ms < T_MAX_AVG_MS && acc_cls >= 0.0 && acc_raw >= 0.0);
    printf ("%-36s %7.2fms %7.2fms %8s\n", "6. Identity latency (delta < 10ms)",
            avg_raw_ms, avg_cls_ms, ok ? "PASS" : "FAIL");
    printf ("   detail: raw=%.2fms classic=%.2fms delta=%.2fms (%d iters)\n",
            avg_raw_ms, avg_cls_ms, delta_ms, T_PERF_ITERS);
    if (ok)
      passed++;
  }

  /* 7. End-to-end integration through public egis_engine.h contract:
   *    enroll -> finish -> gallery_load -> verify / identify / verify_raw_ok */
  {
    EgisEngine *eng = egis_engine_new ();
    int ok = 0;

    if (eng && egis_enroll_begin (eng) == 0 && egis_gallery_capacity (eng) >= 1)
      {
        int stored = 0;
        int last_rc = 0;
        int enroll_ok = 1;
        uint8_t frame[EGIS_IMG_SIZE];

        for (int k = 0; k < EGIS_ENROLL_STAGES; k++)
          {
            WarpSpec wk = {
              (double) ((k % 3) - 1) * 7.0,
              (double) (((k / 3) % 3) - 1) * 5.0,
              (double) ((k % 2) ? 3.5 : -3.5) * (k >= 9 ? 1.5 : 1.0),
              0.0,
              1.5 + 0.2 * (double) (k % 4),
              7000ULL + (uint64_t) k
            };
            int prog = 0;
            int tries = 0;
            int rc;

            render_finger (&fa, &wk, frame);
            do
              {
                rc = egis_enroll_add (eng, frame, &prog);
                tries++;
              }
            while (rc == 5 && tries <= 4);

            if (rc != 1 && rc != 2)
              {
                enroll_ok = 0;
                last_rc = rc;
                break;
              }
            stored++;
            last_rc = rc;
          }

        if (enroll_ok && stored == EGIS_ENROLL_STAGES && last_rc == 2)
          {
            int tsz = egis_enroll_finish (eng, NULL, 0);
            uint8_t *tblob = tsz > 0 ? malloc ((size_t) tsz) : NULL;

            if (tblob && egis_enroll_finish (eng, tblob, tsz) == tsz)
              {
                const uint8_t *blobs[1] = { tblob };
                int sizes[1] = { tsz };

                if (egis_gallery_load (eng, blobs, sizes, 1) == 0)
                  {
                    int v_gen = egis_verify (eng, raw_gen_rigid, 0);
                    int v_imp = egis_verify (eng, raw_impostor, 0);
                    int v_flw = egis_verify (eng, raw_flow, 0);
                    int id_gen_idx = -99;
                    int id_imp_idx = -99;
                    int id_flw_idx = -99;
                    int id_gen = egis_identify (eng, raw_gen_rigid, &id_gen_idx);
                    int id_imp = egis_identify (eng, raw_impostor, &id_imp_idx);
                    int id_flw = egis_identify (eng, raw_flow, &id_flw_idx);
                    int raw_gen_ok = egis_verify_raw_ok (eng, raw_gen_rigid, 0);
                    int raw_imp_ok = egis_verify_raw_ok (eng, raw_impostor, 0);
                    int raw_grad_ok = egis_verify_raw_ok (eng, raw_grad, 0);

                    ok = (v_gen >= EGIS_THRESHOLD &&
                          id_gen >= EGIS_THRESHOLD && id_gen_idx == 0 &&
                          v_imp == 0 &&
                          id_imp == 0 && id_imp_idx == -1 &&
                          v_flw == 0 &&
                          id_flw == 0 && id_flw_idx == -1 &&
                          raw_gen_ok == 1 &&
                          raw_imp_ok == 1 &&
                          raw_grad_ok == 0);
                    printf ("%-36s %9d %9d %8s\n", "7. Engine E2E (verify/identify/raw)",
                            v_gen, v_imp, ok ? "PASS" : "FAIL");
                    printf ("   detail: verify gen=%d imp=%d flow=%d | "
                            "identify gen=%d(idx=%d) imp=%d(idx=%d) flow=%d(idx=%d) | "
                            "raw_ok gen=%d imp=%d grad=%d\n",
                            v_gen, v_imp, v_flw,
                            id_gen, id_gen_idx, id_imp, id_imp_idx, id_flw, id_flw_idx,
                            raw_gen_ok, raw_imp_ok, raw_grad_ok);
                  }
              }
            free (tblob);
          }
        else
          {
            printf ("%-36s %9s %9s %8s\n", "7. Engine E2E (verify/identify/raw)",
                    "ERR", "ERR", "FAIL");
            printf ("   detail: enroll failed stored=%d last_rc=%d\n", stored, last_rc);
          }
      }
    else
      {
        printf ("%-36s %9s %9s %8s\n", "7. Engine E2E (verify/identify/raw)",
                "ERR", "ERR", "FAIL");
      }

    egis_engine_free (eng);
    if (ok)
      passed++;
  }

  /* 8. Regression: 2nd+3rd harmonic ridge profile with spatially varying
   *    contrast/period (both flow-only and impostor with distinct pores).
   *    Global harmonic regression leaks locally and falsely accepts both. */
  {
    FingerSpec hflow, himp_a, himp_b;
    uint8_t raw_hf_a[EM_N], raw_hf_b[EM_N];
    uint8_t raw_hi_a[EM_N], raw_hi_b[EM_N];
    EmFrame f_hf_a, f_hf_b, f_hi_a, f_hi_b;
    double cls_hf, raw_hf, cls_hi, raw_hi;
    int ok;

    init_base_finger (&hflow);
    hflow.flow_only = 1;
    hflow.period = 5.51;
    hflow.base_theta = -8.3 * T_PI / 180.0;
    hflow.ridge_amp = 61.0;

    init_base_finger (&himp_a);
    himp_a.period = 5.97;
    himp_a.base_theta = -7.86 * T_PI / 180.0;
    himp_a.ridge_amp = 57.0;
    himp_a.ndisloc = 0;
    populate_fine_detail (&himp_a, 0x8001A1A1A1A1A1A1ULL);
    himp_a.npores = 30;
    himp_a.nblobs = 18;

    init_base_finger (&himp_b);
    himp_b.period = 5.97;
    himp_b.base_theta = -7.86 * T_PI / 180.0;
    himp_b.ridge_amp = 57.0;
    himp_b.ndisloc = 0;
    populate_fine_detail (&himp_b, 0x8002B2B2B2B2B2B2ULL);
    himp_b.npores = 30;
    himp_b.nblobs = 18;

    /* 8a: pure flow-only with shared 2nd+3rd harmonics + varying contrast */
    render_harmonic_attack (&hflow, 0.27, -0.10, 0.06, 0.10, 0.18, 3.0, 8101ULL, raw_hf_a);
    render_harmonic_attack (&hflow, 0.25, -0.10, 0.06, 0.10, -0.12, 3.5, 8102ULL, raw_hf_b);
    /* 8b: distinct impostors sharing flow, phase, and 2nd+3rd harmonics */
    render_harmonic_attack (&himp_a, 0.24, 0.12, 0.04, 0.06, 0.18, 2.0, 8201ULL, raw_hi_a);
    render_harmonic_attack (&himp_b, 0.24, 0.12, 0.04, 0.06, -0.12, 2.0, 8202ULL, raw_hi_b);

    em_frame_compute (raw_hf_a, &f_hf_a);
    em_frame_compute (raw_hf_b, &f_hf_b);
    em_frame_compute (raw_hi_a, &f_hi_a);
    em_frame_compute (raw_hi_b, &f_hi_b);

    cls_hf = em_match (&f_hf_a, &f_hf_b);
    raw_hf = em_match_raw (&f_hf_a, &f_hf_b, raw_hf_a, raw_hf_b);
    cls_hi = em_match (&f_hi_a, &f_hi_b);
    raw_hi = em_match_raw (&f_hi_a, &f_hi_b, raw_hi_a, raw_hi_b);

    ok = (cls_hf >= EM_FQ_GATE_FROM && fabs (raw_hf - EM_ID_REJECT) < 1e-9 &&
          cls_hi >= EM_FQ_GATE_FROM && fabs (raw_hi - EM_ID_REJECT) < 1e-9);
    printf ("%-36s %9.4f %9.4f %8s\n", "8. Harmonic leak (flow/impostor)",
            raw_hf > raw_hi ? raw_hf : raw_hi,
            cls_hf < cls_hi ? cls_hf : cls_hi,
            ok ? "PASS" : "FAIL");
    printf ("   detail: flow raw=%.4f cls=%.4f | impostor raw=%.4f cls=%.4f\n",
            raw_hf, cls_hf, raw_hi, cls_hi);
    if (ok)
      passed++;
  }

  printf ("--------------------------------------------------------------------\n");
  printf ("Summary: %d/%d passed\n", passed, total);
  return (passed == total) ? 0 : 1;
}
