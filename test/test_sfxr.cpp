// sfxr.h: sfxr synth core with output resampled from 44.1 kHz.
#include "framework.h"
#include "../sfxr.h"
#include <cstdlib>
#include <vector>

static SfxrVoice gV;  // about 4.3 KB

static std::vector<int16_t> renderAll(const SfxrParams &p, uint32_t rate, uint32_t seed,
                                      int16_t amp) {
  std::vector<int16_t> out;
  int16_t blk[256];
  sfxrStart(gV, p, rate, seed);
  int n;
  do {
    n = sfxrRender(gV, blk, 256, amp);
    out.insert(out.end(), blk, blk + n);
  } while (n == 256);
  return out;
}

static SfxrParams flatSquare() {
  SfxrParams p;
  p.p_env_sustain = 0.5f;  // 25000 steps, about 0.57 s
  p.p_env_decay = 0.0f;
  return p;
}

TEST(sfxr, duracion_sigue_envolvente) {
  SfxrParams p;
  p.p_env_attack = 0.1f;   // 1000 steps
  p.p_env_sustain = 0.2f;  // 4000 steps
  p.p_env_decay = 0.3f;    // 9000 steps
  // At 44.1 kHz each output sample is one step. Each stage adds one step.
  CHECK_EQ(renderAll(p, 44100, 1, 1000).size(), (size_t)(1000 + 4000 + 9000 + 3));
  size_t n16 = renderAll(p, 16000, 1, 1000).size();
  CHECK_RANGE(n16, (size_t)5080, (size_t)5082);  // 14003 * 16000 / 44100 = 5080.5
}

TEST(sfxr, cuadrada_llega_a_amp) {
  std::vector<int16_t> s = renderAll(flatSquare(), 16000, 1, 700);
  int16_t lo = 0, hi = 0;
  for (int16_t v : s) {
    if (v > hi) hi = v;
    if (v < lo) lo = v;
  }
  // The minimum high-pass coefficient (1e-5) adds about 1% edge overshoot.
  CHECK_RANGE(hi, 693, 707);
  CHECK_RANGE(lo, -707, -693);
}

TEST(sfxr, frecuencia_base) {
  SfxrParams p = flatSquare();
  p.p_base_freq = 0.5f;  // period (int)(100 / 0.251) = 398 of 352800 Hz -> 886.4 Hz
  std::vector<int16_t> s = renderAll(p, 16000, 1, 1000);
  int rises = 0;
  for (size_t i = 1; i < s.size(); i++)
    if (s[i - 1] <= 0 && s[i] > 0) rises++;
  double hz = rises * 16000.0 / s.size();
  CHECK_RANGE(hz, 868.7, 904.1);  // 886.4 Hz +/- 2%
}

TEST(sfxr, misma_semilla_mismo_ruido) {
  SfxrParams p;
  p.wave_type = SFXR_NOISE;
  std::vector<int16_t> a = renderAll(p, 16000, 42, 1000);
  std::vector<int16_t> b = renderAll(p, 16000, 42, 1000);
  std::vector<int16_t> c = renderAll(p, 16000, 43, 1000);
  CHECK(a == b);
  CHECK(a != c);
}

TEST(sfxr, recorta_sin_desbordar) {
  SfxrParams p;
  p.wave_type = SFXR_SINE;
  p.p_env_punch = 1.0f;  // sine at 3x envelope: 6x amp
  std::vector<int16_t> s = renderAll(p, 16000, 1, 30000);
  int16_t hi = 0;
  for (int16_t v : s)
    if (v > hi) hi = v;
  CHECK_EQ(hi, (int16_t)32767);
}

TEST(sfxr, envolvente_vacia_termina) {
  SfxrParams p;
  p.p_env_sustain = 0.0f;
  p.p_env_decay = 0.0f;
  std::vector<int16_t> s = renderAll(p, 44100, 1, 1000);
  CHECK_EQ(s.size(), (size_t)3);
  for (int16_t v : s) CHECK_RANGE(v, -3000, 3000);
}

TEST(sfxr, limite_de_frecuencia_termina) {
  SfxrParams p;
  p.p_env_sustain = 1.0f;  // 100000 steps if nothing stops it
  p.p_base_freq = 0.6f;
  p.p_freq_limit = 0.3f;
  p.p_freq_ramp = -0.5f;   // pitch falls until it reaches the limit
  CHECK(renderAll(p, 44100, 1, 1000).size() < (size_t)100000);
}
