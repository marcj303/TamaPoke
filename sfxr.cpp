/*
   Synth core ported from sfxr (source/main.cpp: ResetSample, SynthSample).

   Copyright (c) 2007 Tomas Pettersson <drpetter@gmail.com>

   Permission is hereby granted, free of charge, to any person obtaining a copy
   of this software and associated documentation files (the "Software"), to deal
   in the Software without restriction, including without limitation the rights
   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
   copies of the Software, and to permit persons to whom the Software is
   furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
   THE SOFTWARE.
*/

#include "sfxr.h"
#include <math.h>
#include <stdlib.h>

// sfxr steps envelopes and slides at 44.1 kHz. Parameter scales depend on it.
static const uint32_t SYNTH_RATE = 44100;
static const float PI_F = 3.14159265f;

// xorshift32 replaces rand(). Output is uniform on [0, range].
static float frnd(SfxrVoice &v, float range) {
  uint32_t x = v.rng;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  v.rng = x;
  return (float)(x % 10001) / 10000 * range;
}

// Envelope stages can have zero length. The divisor of 1 avoids 0/0.
static float envFrac(const SfxrVoice &v, int stage) {
  int len = v.env_length[stage];
  return (float)v.env_time / (len > 0 ? len : 1);
}

static void resetSample(SfxrVoice &v, bool restart) {
  const SfxrParams &p = v.p;
  if (!restart) v.phase = 0;
  v.fperiod = 100.0 / (p.p_base_freq * p.p_base_freq + 0.001);
  v.period = (int)v.fperiod;
  v.fmaxperiod = 100.0 / (p.p_freq_limit * p.p_freq_limit + 0.001);
  v.fslide = 1.0 - pow((double)p.p_freq_ramp, 3.0) * 0.01;
  v.fdslide = -pow((double)p.p_freq_dramp, 3.0) * 0.000001;
  v.square_duty = 0.5f - p.p_duty * 0.5f;
  v.square_slide = -p.p_duty_ramp * 0.00005f;
  if (p.p_arp_mod >= 0.0f)
    v.arp_mod = 1.0 - pow((double)p.p_arp_mod, 2.0) * 0.9;
  else
    v.arp_mod = 1.0 + pow((double)p.p_arp_mod, 2.0) * 10.0;
  v.arp_time = 0;
  v.arp_limit = (int)(powf(1.0f - p.p_arp_speed, 2.0f) * 20000 + 32);
  if (p.p_arp_speed == 1.0f) v.arp_limit = 0;
  if (restart) return;

  v.fltp = 0.0f;
  v.fltdp = 0.0f;
  v.fltw = powf(p.p_lpf_freq, 3.0f) * 0.1f;
  v.fltw_d = 1.0f + p.p_lpf_ramp * 0.0001f;
  v.fltdmp = 5.0f / (1.0f + powf(p.p_lpf_resonance, 2.0f) * 20.0f) * (0.01f + v.fltw);
  if (v.fltdmp > 0.8f) v.fltdmp = 0.8f;
  v.fltphp = 0.0f;
  v.flthp = powf(p.p_hpf_freq, 2.0f) * 0.1f;
  v.flthp_d = 1.0f + p.p_hpf_ramp * 0.0003f;

  v.vib_phase = 0.0f;
  v.vib_speed = powf(p.p_vib_speed, 2.0f) * 0.01f;
  v.vib_amp = p.p_vib_strength * 0.5f;

  v.env_vol = 0.0f;
  v.env_stage = 0;
  v.env_time = 0;
  v.env_length[0] = (int)(p.p_env_attack * p.p_env_attack * 100000.0f);
  v.env_length[1] = (int)(p.p_env_sustain * p.p_env_sustain * 100000.0f);
  v.env_length[2] = (int)(p.p_env_decay * p.p_env_decay * 100000.0f);

  v.fphase = powf(p.p_pha_offset, 2.0f) * 1020.0f;
  if (p.p_pha_offset < 0.0f) v.fphase = -v.fphase;
  v.fdphase = powf(p.p_pha_ramp, 2.0f) * 1.0f;
  if (p.p_pha_ramp < 0.0f) v.fdphase = -v.fdphase;
  v.iphase = abs((int)v.fphase);
  v.ipp = 0;
  for (int i = 0; i < 1024; i++) v.phaser_buffer[i] = 0.0f;

  for (int i = 0; i < 32; i++) v.noise_buffer[i] = frnd(v, 2.0f) - 1.0f;

  v.rep_time = 0;
  v.rep_limit = (int)(powf(1.0f - p.p_repeat_speed, 2.0f) * 20000 + 32);
  if (p.p_repeat_speed == 0.0f) v.rep_limit = 0;
}

// One 44.1 kHz step. Clears v.playing on the last step.
static float synthStep(SfxrVoice &v) {
  const SfxrParams &p = v.p;

  v.rep_time++;
  if (v.rep_limit != 0 && v.rep_time >= v.rep_limit) {
    v.rep_time = 0;
    resetSample(v, true);
  }

  // frequency envelopes and arpeggios
  v.arp_time++;
  if (v.arp_limit != 0 && v.arp_time >= v.arp_limit) {
    v.arp_limit = 0;
    v.fperiod *= v.arp_mod;
  }
  v.fslide += v.fdslide;
  v.fperiod *= v.fslide;
  if (v.fperiod > v.fmaxperiod) {
    v.fperiod = v.fmaxperiod;
    if (p.p_freq_limit > 0.0f) v.playing = false;
  }
  double rfperiod = v.fperiod;
  if (v.vib_amp > 0.0f) {
    v.vib_phase += v.vib_speed;
    rfperiod = v.fperiod * (1.0 + sinf(v.vib_phase) * v.vib_amp);
  }
  v.period = (int)rfperiod;
  if (v.period < 8) v.period = 8;
  v.square_duty += v.square_slide;
  if (v.square_duty < 0.0f) v.square_duty = 0.0f;
  if (v.square_duty > 0.5f) v.square_duty = 0.5f;

  // volume envelope
  v.env_time++;
  if (v.env_time > v.env_length[v.env_stage]) {
    v.env_time = 0;
    v.env_stage++;
    if (v.env_stage == 3) v.playing = false;
  }
  if (v.env_stage == 0) v.env_vol = envFrac(v, 0);
  if (v.env_stage == 1) v.env_vol = 1.0f + (1.0f - envFrac(v, 1)) * 2.0f * p.p_env_punch;
  if (v.env_stage == 2) v.env_vol = 1.0f - envFrac(v, 2);

  // phaser step
  v.fphase += v.fdphase;
  v.iphase = abs((int)v.fphase);
  if (v.iphase > 1023) v.iphase = 1023;

  if (v.flthp_d != 0.0f) {
    v.flthp *= v.flthp_d;
    if (v.flthp < 0.00001f) v.flthp = 0.00001f;
    if (v.flthp > 0.1f) v.flthp = 0.1f;
  }

  float ssample = 0.0f;
  for (int si = 0; si < 8; si++) {  // 8x supersampling
    float sample = 0.0f;
    v.phase++;
    if (v.phase >= v.period) {
      v.phase %= v.period;
      if (p.wave_type == SFXR_NOISE)
        for (int i = 0; i < 32; i++) v.noise_buffer[i] = frnd(v, 2.0f) - 1.0f;
    }
    // base waveform
    float fp = (float)v.phase / v.period;
    switch (p.wave_type) {
      case SFXR_SQUARE:
        sample = fp < v.square_duty ? 0.5f : -0.5f;
        break;
      case SFXR_SAWTOOTH:
        sample = 1.0f - fp * 2;
        break;
      case SFXR_SINE:
        sample = sinf(fp * 2 * PI_F);
        break;
      case SFXR_NOISE:
        sample = v.noise_buffer[v.phase * 32 / v.period];
        break;
    }
    // lp filter
    float pp = v.fltp;
    v.fltw *= v.fltw_d;
    if (v.fltw < 0.0f) v.fltw = 0.0f;
    if (v.fltw > 0.1f) v.fltw = 0.1f;
    if (p.p_lpf_freq != 1.0f) {
      v.fltdp += (sample - v.fltp) * v.fltw;
      v.fltdp -= v.fltdp * v.fltdmp;
    } else {
      v.fltp = sample;
      v.fltdp = 0.0f;
    }
    v.fltp += v.fltdp;
    // hp filter
    v.fltphp += v.fltp - pp;
    v.fltphp -= v.fltphp * v.flthp;
    sample = v.fltphp;
    // phaser
    v.phaser_buffer[v.ipp & 1023] = sample;
    sample += v.phaser_buffer[(v.ipp - v.iphase + 1024) & 1023];
    v.ipp = (v.ipp + 1) & 1023;
    ssample += sample * v.env_vol;
  }
  return ssample / 8;
}

void sfxrStart(SfxrVoice &v, const SfxrParams &p, uint32_t outRate, uint32_t seed) {
  v.p = p;
  v.outRate = (outRate == 0 || outRate > SYNTH_RATE) ? SYNTH_RATE : outRate;
  v.acc = 0;
  v.rng = seed ? seed : 1;  // xorshift32 stays at 0 forever
  resetSample(v, false);
  v.playing = true;
}

int sfxrRender(SfxrVoice &v, int16_t *out, int n, int16_t amp) {
  int i = 0;
  while (i < n && v.playing) {
    // Each output sample is the mean of the 44.1 kHz steps it covers.
    float sum = 0.0f;
    int steps = 0;
    v.acc += SYNTH_RATE;
    while (v.acc >= v.outRate && v.playing) {
      v.acc -= v.outRate;
      sum += synthStep(v);
      steps++;
    }
    // The phaser at zero offset doubles the signal: a square wave reaches +/-1.
    float s = sum / steps * amp;
    if (s > 32767.0f) s = 32767.0f;
    if (s < -32767.0f) s = -32767.0f;
    out[i++] = (int16_t)s;
  }
  return i;
}
