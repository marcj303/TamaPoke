#include "audio.h"
#include "pin_config.h"
#include <Arduino.h>
#include <Wire.h>
#include <ESP_I2S.h>
#include <Preferences.h>
#include "sfxr.h"

#if HAS_AUDIO

// ---------------------------------------------------------------------------
// Audio del TamaPoke: códec ES8311 (DAC -> amplificador PA -> altavoz) por I2S.
// Init del ES8311 portado del driver oficial de Espressif (esp-bsp), fijado a
// MCLK=4.096MHz (256*fs), 16kHz, 16-bit, esclavo I2S. Los efectos son tonos
// cuadrados (estilo Game Boy) sintetizados en una tarea aparte para no
// bloquear el loop de juego.
// ---------------------------------------------------------------------------

#define ES8311_ADDR 0x18
#define SAMPLE_RATE 16000

// Volume level (audio.h) until the user picks one in settings. The board can redefine it.
#ifndef VOL_DEFAULT
#define VOL_DEFAULT 0
#endif

// 1: effects come from the sfxr synth (sfxr.h). 0: square-wave notes. The board can redefine it.
#ifndef AUDIO_SFXR
#define AUDIO_SFXR 0
#endif

static I2SClass i2s;
static bool gReady = false;
static bool gOn = true;
static bool gSleeping = false;
static uint8_t gVol = VOL_DEFAULT;  // nivel de volumen (audio.h): 0 alto, 1 medio, 2 bajo
static bool gIdle = false;          // sin interaccion reciente (ver power.h): el amplificador consume en reposo
static uint32_t gAmpHoldUntil = 0;  // un efecto pedido en reposo mantiene el amplificador encendido hasta aqui
static bool gAmpHold = false;       // (indicador aparte: asi la comparacion no falla al dar la vuelta millis())
static uint32_t gAmpOnAt = 0;       // cuando se encendio el amplificador
static volatile bool gPlaying = false;  // la tarea de audio esta enviando un efecto al I2S
static QueueHandle_t gQ = nullptr;

// El NS4150B tarda bastante mas de 8 ms en estabilizarse tras cada apagado, asi
// que encenderlo justo antes de cada efecto se comia los cortos: el jingle de
// arranque (440 ms) se oia y los pitidos de 35 ms no. Se deja encendido mientras
// haya sonido y la mascota este despierta, como en el ejemplo verificado de
// Waveshare, y solo se apaga al dormir o al silenciar.
static void updateAmplifierPower() {
  // gReady evita encenderlo en una placa donde el codec no arranco: ahi el
  // amplificador solo aportaria siseo, porque no va a sonar nada.
  if (gAmpHold && (int32_t)(gAmpHoldUntil - millis()) <= 0) gAmpHold = false;
  bool idleOff = gIdle && !gAmpHold;
  static int last = -1;  // solo se escribe el pin si cambia
  // un efecto ya empezado termina aunque el bicho se duerma (el bostezo del boton de luz)
  int want = (gReady && gOn && (gPlaying || (!gSleeping && !idleOff))) ? HIGH : LOW;
  if (want != last) {
    last = want;
    if (want == HIGH) gAmpOnAt = millis();
    digitalWrite(PA, want);
  }
}

// ---- I2C del códec ----
static bool esW(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}
static uint8_t esR(uint8_t reg) {
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  Wire.endTransmission(false);
  Wire.requestFrom(ES8311_ADDR, 1);
  return Wire.available() ? Wire.read() : 0;
}

// Secuencia de init VERIFICADA EN ESTA PLACA (proyecto PlaneRadar2.0, misma
// Waveshare 1.75). Clave: reloj DERIVADO DEL BCLK (reg01=0xBF, sin MCLK externo)
// y referencia interna que alimenta el DAC (reg44=0x58); sin esos dos el codec
// respondia por I2C pero no salia audio. 16kHz, 16-bit, esclavo I2S.
static bool es8311Init() {
  Wire.beginTransmission(ES8311_ADDR);
  if (Wire.endTransmission() != 0) return false;

  // open()
  esW(0x0D, 0xFA); esW(0x44, 0x08); esW(0x44, 0x08);  // power up + quirk de 1a escritura
  esW(0x01, 0x30); esW(0x02, 0x00); esW(0x03, 0x10); esW(0x16, 0x24);
  esW(0x04, 0x10); esW(0x05, 0x00); esW(0x0B, 0x00); esW(0x0C, 0x00);
  esW(0x10, 0x1F); esW(0x11, 0x7F);
  esW(0x00, 0x80); esW(0x00, 0x80);                   // reset clock, esclavo
  esW(0x01, 0xBF);                                    // clk src = BCLK (sin MCLK externo)
  { uint8_t r = esR(0x06); r &= ~0x20; esW(0x06, r); }  // SCLK no invertido
  esW(0x13, 0x10); esW(0x1B, 0x0A); esW(0x1C, 0x6A);
  esW(0x44, 0x58);                                    // referencia interna -> alimenta el DAC

  // config_sample(): BCLK*8 = DIG_MCLK
  esW(0x02, 0x18); esW(0x05, 0x00); esW(0x03, 0x10); esW(0x04, 0x20);
  { uint8_t r = esR(0x07); r &= 0xC0; esW(0x07, r); }
  esW(0x08, 0xFF);
  { uint8_t r = esR(0x06); r &= 0xE0; r |= 0x03; esW(0x06, r); }  // bclk_div=4

  // formato I2S 16-bit
  esW(0x09, 0x0C); esW(0x0A, 0x0C);

  // start() DAC esclavo
  esW(0x00, 0x80); esW(0x01, 0xBF); esW(0x09, 0x0C); esW(0x0A, 0x0C);
  esW(0x17, 0xBF); esW(0x0E, 0x02); esW(0x12, 0x00); esW(0x14, 0x1A);
  esW(0x0D, 0x01); esW(0x15, 0x40); esW(0x37, 0x08); esW(0x45, 0x00);

  // volumen + unmute
  esW(0x32, 0xBF);                                    // volumen DAC ~0 dB
  { uint8_t r = esR(0x31); r &= 0x9F; esW(0x31, r); }  // unmute
  return true;
}

static int16_t buf[256 * 2];  // estéreo intercalado (L=R)

#if AUDIO_SFXR
// ---- sfxr effects ----
// Each effect plays its parts back to back. Field values are jsfxr slider
// values, so a jsfxr export maps field by field. Envelope time in s = p^2 * 2.268.

// sfxr p_base_freq of each note: sqrt(Hz / 3528 - 0.001).
static constexpr float SFXR_C5 = 0.3838f, SFXR_E5 = 0.4311f, SFXR_G5 = 0.4703f,
                       SFXR_A5 = 0.4984f, SFXR_C6 = 0.5437f;

static const SfxrParams P_TAP[] = {
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1150f, .p_env_decay = 0.2100f,
   .p_base_freq = SFXR_A5, .p_freq_ramp = 0.15f, .p_duty = 0.5f, .p_lpf_freq = 0.5f, .p_hpf_freq = 0.1f},
};
static const SfxrParams P_EAT[] = {
  // A gulp: rises about one octave from 250 Hz.
  {.wave_type = SFXR_SINE, .p_env_sustain = 0.2100f, .p_env_decay = 0.2970f, .p_base_freq = 0.2643f,
   .p_freq_ramp = 0.17f},
};
static const SfxrParams P_PLAY[] = {
  // The arpeggio jumps a fourth after 60 ms.
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.0939f, .p_env_punch = 0.5f, .p_env_decay = 0.2970f,
   .p_base_freq = SFXR_G5, .p_arp_mod = 0.528f, .p_arp_speed = 0.6385f, .p_duty = 0.4f, .p_lpf_freq = 0.6f},
};
static const SfxrParams P_HEART[] = {
  // The arpeggio jumps a major third after 80 ms.
  {.wave_type = SFXR_SINE, .p_env_sustain = 0.1485f, .p_env_punch = 0.2f, .p_env_decay = 0.4200f,
   .p_base_freq = SFXR_C6, .p_vib_strength = 0.04f, .p_vib_speed = 0.3f, .p_arp_mod = 0.4788f,
   .p_arp_speed = 0.582f},
};
static const SfxrParams P_HATCH[] = {
  {.wave_type = SFXR_NOISE, .p_env_sustain = 0.0664f, .p_env_punch = 0.5f, .p_env_decay = 0.1150f,
   .p_base_freq = 0.6f, .p_freq_ramp = -0.2f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1150f, .p_env_punch = 0.3f, .p_env_decay = 0.2100f,
   .p_base_freq = SFXR_C5, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1150f, .p_env_punch = 0.3f, .p_env_decay = 0.2100f,
   .p_base_freq = SFXR_E5, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1150f, .p_env_punch = 0.3f, .p_env_decay = 0.2100f,
   .p_base_freq = SFXR_G5, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1627f, .p_env_punch = 0.3f, .p_env_decay = 0.4200f,
   .p_base_freq = SFXR_C6, .p_vib_strength = 0.05f, .p_vib_speed = 0.3f, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
};
static const SfxrParams P_EVOLVE[] = {
  // Slow rise of about one octave with a 14 Hz warble.
  {.wave_type = SFXR_SQUARE, .p_env_attack = 0.1485f, .p_env_sustain = 0.5556f, .p_env_decay = 0.1878f,
   .p_base_freq = SFXR_C5, .p_freq_ramp = 0.12f, .p_vib_strength = 0.15f, .p_vib_speed = 0.45f,
   .p_duty = 0.5f, .p_lpf_freq = 0.6f},
  // The arpeggio jumps a fifth after 100 ms.
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.2100f, .p_env_punch = 0.4f, .p_env_decay = 0.4696f,
   .p_base_freq = SFXR_C6, .p_vib_strength = 0.05f, .p_vib_speed = 0.3f, .p_arp_mod = 0.6086f,
   .p_arp_speed = 0.5321f, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
};
static const SfxrParams P_MEDAL[] = {
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1328f, .p_env_punch = 0.4f, .p_env_decay = 0.1627f,
   .p_base_freq = SFXR_G5, .p_duty = 0.3f, .p_lpf_freq = 0.6f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1328f, .p_env_punch = 0.4f, .p_env_decay = 0.1627f,
   .p_base_freq = SFXR_G5, .p_duty = 0.3f, .p_lpf_freq = 0.6f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.2572f, .p_env_punch = 0.3f, .p_env_decay = 0.4200f,
   .p_base_freq = SFXR_C6, .p_vib_strength = 0.05f, .p_vib_speed = 0.3f, .p_duty = 0.3f, .p_lpf_freq = 0.6f},
};
static const SfxrParams P_DENY[] = {
  {.wave_type = SFXR_SAWTOOTH, .p_env_sustain = 0.1878f, .p_env_punch = 0.2f, .p_env_decay = 0.2572f,
   .p_base_freq = 0.29f, .p_freq_ramp = -0.2f, .p_lpf_freq = 0.45f, .p_hpf_freq = 0.05f},
};
static const SfxrParams P_BYE[] = {
  {.wave_type = SFXR_SINE, .p_env_sustain = 0.2100f, .p_env_decay = 0.2572f, .p_base_freq = SFXR_G5},
  {.wave_type = SFXR_SINE, .p_env_sustain = 0.2100f, .p_env_decay = 0.2572f, .p_base_freq = SFXR_E5},
  // The pitch sags about one semitone.
  {.wave_type = SFXR_SINE, .p_env_sustain = 0.2572f, .p_env_decay = 0.5144f, .p_base_freq = SFXR_C5,
   .p_freq_ramp = -0.05f, .p_vib_strength = 0.04f, .p_vib_speed = 0.25f},
};
static const SfxrParams P_LEVEL[] = {
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1150f, .p_env_punch = 0.3f, .p_env_decay = 0.1328f,
   .p_base_freq = SFXR_C5, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1150f, .p_env_punch = 0.3f, .p_env_decay = 0.1328f,
   .p_base_freq = SFXR_E5, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1150f, .p_env_punch = 0.3f, .p_env_decay = 0.1328f,
   .p_base_freq = SFXR_G5, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
  {.wave_type = SFXR_SQUARE, .p_env_sustain = 0.1485f, .p_env_punch = 0.3f, .p_env_decay = 0.2970f,
   .p_base_freq = SFXR_C6, .p_duty = 0.5f, .p_lpf_freq = 0.6f},
};

// Each bubble is a 60 ms sine that rises fast. Uneven pitches keep them from sounding like a scale.
#define BUBBLE(f)                                                                              \
  {.wave_type = SFXR_SINE, .p_env_sustain = 0.0664f, .p_env_decay = 0.1485f, .p_base_freq = f, \
   .p_freq_ramp = 0.35f}
static const SfxrParams P_CLEAN[] = {
  BUBBLE(0.45f), BUBBLE(0.55f), BUBBLE(0.40f), BUBBLE(0.60f), BUBBLE(0.48f), BUBBLE(0.52f),
  BUBBLE(0.42f),
};

static const SfxrParams P_SLEEP[] = {
  // A yawn: falls almost one octave from C5 with a slow 2.8 Hz wobble.
  {.wave_type = SFXR_SINE, .p_env_attack = 0.2100f, .p_env_sustain = 0.3637f, .p_env_decay = 0.4200f,
   .p_base_freq = SFXR_C5, .p_freq_ramp = -0.12f, .p_vib_strength = 0.05f, .p_vib_speed = 0.2f},
};

#define PARTS(a) {a, sizeof(a) / sizeof(a[0])}
struct SfxDef { const SfxrParams *parts; uint8_t len; };
static const SfxDef SFX[SFX_COUNT] = {
  PARTS(P_TAP), PARTS(P_EAT), PARTS(P_PLAY), PARTS(P_HEART), PARTS(P_HATCH),
  PARTS(P_EVOLVE), PARTS(P_MEDAL), PARTS(P_DENY), PARTS(P_BYE), PARTS(P_LEVEL), PARTS(P_CLEAN),
  PARTS(P_SLEEP),
};

static SfxrVoice gVoice;  // 4.3 KB: too large for the 4 KB audio task stack
static int16_t gMono[256];
static uint32_t gSeed = 1;

static void playPart(const SfxrParams &p) {
  const int16_t amp = sfxAmp(gVol);
  sfxrStart(gVoice, p, SAMPLE_RATE, gSeed++);
  int n;
  do {
    n = sfxrRender(gVoice, gMono, 256, amp);
    for (int i = 0; i < n; i++) { buf[i * 2] = gMono[i]; buf[i * 2 + 1] = gMono[i]; }
    if (n > 0) i2s.write((uint8_t *)buf, n * 4);
  } while (n == 256);
}

#else
// ---- sintetizador de tono cuadrado ----
struct Note { uint16_t f, ms; };

static const Note N_TAP[]    = {{880, 35}};
static const Note N_EAT[]    = {{660, 45}, {0, 12}, {660, 45}};
static const Note N_PLAY[]   = {{784, 45}, {988, 60}};
static const Note N_HEART[]  = {{1047, 55}, {1319, 90}};
static const Note N_HATCH[]  = {{523, 80}, {659, 80}, {784, 110}, {1047, 170}};
static const Note N_EVOLVE[] = {{523, 80}, {659, 80}, {784, 80}, {1047, 90}, {1319, 230}};
static const Note N_MEDAL[]  = {{784, 70}, {0, 25}, {784, 70}, {0, 25}, {1047, 200}};
static const Note N_DENY[]   = {{300, 110}, {200, 170}};
static const Note N_BYE[]    = {{784, 150}, {659, 150}, {523, 280}};
static const Note N_LEVEL[]  = {{784, 70}, {1047, 130}};

struct SfxDef { const Note *n; uint8_t len; };
static const SfxDef SFX[SFX_COUNT] = {
  {N_TAP, 1}, {N_EAT, 3}, {N_PLAY, 2}, {N_HEART, 2}, {N_HATCH, 4},
  {N_EVOLVE, 5}, {N_MEDAL, 5}, {N_DENY, 2}, {N_BYE, 3}, {N_LEVEL, 2},
  {N_TAP, 1},  // SFX_CLEAN: el toque del boton de bano
  {N_TAP, 1},  // SFX_SLEEP: el toque del boton de luz
};

// reproduce un tono (o silencio si f==0) con rampa de ataque/caida anti-click
static void playTone(uint16_t f, uint16_t ms) {
  int total = SAMPLE_RATE * ms / 1000;
  int half = f ? (SAMPLE_RATE / (2 * f)) : 0;  // medio periodo en muestras
  const int16_t amp = sfxAmp(gVol);
  int phase = 0, done = 0;
  bool high = true;
  while (done < total) {
    int n = total - done; if (n > 256) n = 256;
    for (int i = 0; i < n; i++) {
      int16_t s = 0;
      if (f) {
        s = high ? amp : -amp;
        int idx = done + i;
        if (idx < 64) s = (int16_t)(s * idx / 64);                 // ataque
        else if (idx > total - 96) s = (int16_t)(s * (total - idx) / 96);  // caida
        if (++phase >= half) { phase = 0; high = !high; }
      }
      buf[i * 2] = s; buf[i * 2 + 1] = s;
    }
    i2s.write((uint8_t *)buf, n * 4);
    done += n;
  }
}
#endif  // AUDIO_SFXR

static void audioTask(void *) {
  uint8_t id;
  for (;;) {
    if (xQueueReceive(gQ, &id, portMAX_DELAY) && gOn && !gSleeping && gReady &&
        id < SFX_COUNT) {
      const SfxDef &d = SFX[id];
      gPlaying = true;
      // el NS4150B tarda mas de 8 ms en estabilizarse: si se acaba de encender, el efecto espera
      int32_t since = (int32_t)(millis() - gAmpOnAt);
      if (since >= 0 && since < 50) vTaskDelay(pdMS_TO_TICKS(50 - since));
#if AUDIO_SFXR
      for (uint8_t i = 0; i < d.len; i++) playPart(d.parts[i]);
#else
      for (uint8_t i = 0; i < d.len; i++) playTone(d.n[i].f, d.n[i].ms);
#endif
      // el DMA aun guarda hasta 6 x 240 tramas (90 ms): durmiendo, el amplificador espera a que salgan
      if (gSleeping) vTaskDelay(pdMS_TO_TICKS(100));
      gPlaying = false;
    }
  }
}

void audioBegin() {
  // I2S primero: arranca el MCLK que necesita el códec para engancharse
  pinMode(PA, OUTPUT);
  digitalWrite(PA, LOW);   // hasta saber si el sonido esta activado

  i2s.setPins(I2S_BCK_IO, I2S_WS_IO, I2S_DO_IO, I2S_DI_IO, I2S_MCK_IO);
  if (!i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT,
                 I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH)) {
    Serial.println("I2S begin fallo");
    return;
  }
  if (!es8311Init()) { Serial.println("ES8311 no responde (audio off)"); return; }

  Preferences p;
  p.begin("tamapoke", true);
  gOn = p.getBool("snd", true);
  gVol = p.getUChar("vol", VOL_DEFAULT) % VOL_LEVELS;
  p.end();

  gReady = true;
  updateAmplifierPower();
  gQ = xQueueCreate(8, sizeof(uint8_t));
  xTaskCreatePinnedToCore(audioTask, "audio", 4096, nullptr, 1, nullptr, 0);
  sfxPlay(SFX_HATCH);  // jingle de arranque (confirma que suena)
}

bool audioBusy() { return gPlaying || (gAmpHold && (int32_t)(gAmpHoldUntil - millis()) > 0); }

void sfxPlay(uint8_t id) {
  if (gReady && gOn && gQ) {
    if (gIdle) {  // un aviso en reposo (p. ej. "listo para evolucionar") tiene que oirse
      gAmpHoldUntil = millis() + 4000;
      gAmpHold = true;
      updateAmplifierPower();
    }
    xQueueSend(gQ, &id, 0);  // descarta si la cola esta llena
  }
}

void audioSetEnabled(bool on) {
  gOn = on;
  updateAmplifierPower();
  Preferences p;
  p.begin("tamapoke", false);
  p.putBool("snd", on);
  p.end();
}
bool audioEnabled() { return gOn; }

void audioSetVolume(uint8_t level) {
  gVol = level % VOL_LEVELS;
  Preferences p;
  p.begin("tamapoke", false);
  p.putUChar("vol", gVol);
  p.end();
}
uint8_t audioVolume() { return gVol; }

void audioSetSleeping(bool sleeping) {
  if (gSleeping == sleeping) return;
  gSleeping = sleeping;
  updateAmplifierPower();  // durmiendo no hay efectos: amp apagado, sin consumo
}

void audioSetIdle(bool idle) {
  gIdle = idle;
  updateAmplifierPower();  // tambien cuando vence el mantenimiento de un aviso
}

#else
// placa sin codec ES8311 (Guition 4848S040): sin altavoz; los efectos se
// ignoran pero el ajuste de audio sigue pudiendo activarse/desactivarse
static bool gOn = true;
static uint8_t gVol = 0;  // solo en RAM: sin altavoz no hay nada que persistir
void audioBegin() {}
void sfxPlay(uint8_t) {}
void audioSetEnabled(bool on) { gOn = on; }
bool audioEnabled() { return gOn; }
void audioSetVolume(uint8_t level) { gVol = level % VOL_LEVELS; }
uint8_t audioVolume() { return gVol; }
void audioSetSleeping(bool) {}
bool audioBusy() { return false; }
void audioSetIdle(bool) {}
#endif
