#pragma once
#include <stdint.h>

enum : uint8_t { SFXR_SQUARE = 0, SFXR_SAWTOOTH, SFXR_SINE, SFXR_NOISE };

// sfxr sound effect parameters. Names, ranges and order match jsfxr
// (sfxr.js Params), so a jsfxr export maps field by field.
// SIGNED fields take -1..1. The other fields take 0..1.
struct SfxrParams {
  uint8_t wave_type = SFXR_SQUARE;
  float p_env_attack = 0.0f;
  float p_env_sustain = 0.3f;
  float p_env_punch = 0.0f;
  float p_env_decay = 0.4f;
  float p_base_freq = 0.3f;  // Hz = 3528 * (p^2 + 0.001)
  float p_freq_limit = 0.0f;
  float p_freq_ramp = 0.0f;   // SIGNED
  float p_freq_dramp = 0.0f;  // SIGNED
  float p_vib_strength = 0.0f;
  float p_vib_speed = 0.0f;
  float p_arp_mod = 0.0f;  // SIGNED
  float p_arp_speed = 0.0f;
  float p_duty = 0.0f;
  float p_duty_ramp = 0.0f;  // SIGNED
  float p_repeat_speed = 0.0f;
  float p_pha_offset = 0.0f;  // SIGNED
  float p_pha_ramp = 0.0f;    // SIGNED
  float p_lpf_freq = 1.0f;
  float p_lpf_ramp = 0.0f;  // SIGNED
  float p_lpf_resonance = 0.0f;
  float p_hpf_freq = 0.0f;
  float p_hpf_ramp = 0.0f;  // SIGNED
};

// State of one playing effect. The phaser buffer makes it about 4.3 KB.
struct SfxrVoice {
  SfxrParams p;
  bool playing;
  uint32_t outRate;
  uint32_t acc;  // resampler phase, in units of 1/(44100 * outRate) s
  uint32_t rng;
  int phase;
  double fperiod, fmaxperiod, fslide, fdslide;
  int period;
  float square_duty, square_slide;
  int env_stage, env_time, env_length[3];
  float env_vol;
  float fphase, fdphase;
  int iphase;
  float phaser_buffer[1024];
  int ipp;
  float noise_buffer[32];
  float fltp, fltdp, fltw, fltw_d, fltdmp, fltphp, flthp, flthp_d;
  float vib_phase, vib_speed, vib_amp;
  int rep_time, rep_limit, arp_time, arp_limit;
  double arp_mod;
};

// Starts an effect. outRate is the output rate in Hz, at most 44100.
// seed selects the noise sequence. Equal seeds give equal output.
void sfxrStart(SfxrVoice &v, const SfxrParams &p, uint32_t outRate, uint32_t seed);

// Writes up to n mono samples at outRate.
// A square wave at full envelope peaks at +/-amp.
// Returns the count written. A count below n means the effect ended.
int sfxrRender(SfxrVoice &v, int16_t *out, int n, int16_t amp);
