#ifndef SPEAKER_H
#define SPEAKER_H

// =========================================================================================
// speaker.h — modem speaker: dial tone, DTMF, handshake, busy and ring sounds
//
// Hardware: passive piezo (or small speaker via a transistor) between SPEAKER_PIN and GND.
//           Default GPIO 15 = Pico physical pin 20. Active (self-oscillating) buzzers won't work.
//
// Audio is synthesised on core 1 (setup1/loop1 in the .ino) at 15625 samples/s and output
// as 8-bit PWM (~1 MHz carrier). Core 0 only queues short "segments" (up to two sine tones
// and/or noise, for N ms), so the Z80 emulation never waits for sound and the sound keeps
// playing while core 0 is blocked in e.g. a TCP connect.
//
// Hayes controls:
//   ATM0  speaker off          ATL0  quietest
//   ATM1  on (default)         ATL1  low
//   ATM2  on (same as M1)      ATL2  medium (default)
//   ATM3  off while dialing,   ATL3  loud
//         on for handshake / busy / ring
// =========================================================================================

#ifdef USE_SPEAKER

#include <hardware/pwm.h>
#include <hardware/gpio.h>
#include <hardware/sync.h>
#include <math.h>

#ifndef SPEAKER_PIN
#define SPEAKER_PIN 15
#endif

#define SPK_RATE     15625u          // samples/s → exactly 64 µs per sample
#define SPK_US       64u
#define SPK_MAXSEG   64

typedef struct {
    uint16 f1, f2;   // Hz, 0 = none
    uint16 ms;       // duration
    uint8  noise;    // 0 = none, else noise amplitude share (0..255)
} spk_seg_t;

// ---- shared between cores ----
static spk_seg_t        spk_seq[SPK_MAXSEG];
static volatile uint8   spk_len = 0;   // segments valid in spk_seq
static volatile uint32  spk_gen = 0;   // bumped when a new sequence replaces the old one
static volatile uint16  spk_amp = 160; // output gain /128; above 128 the waveform clips (louder, buzzier)

// ---- core 0 settings ----
static uint8 spk_mode  = 1;            // ATM
static uint8 spk_level = 2;            // ATL
// ATL0..3. L2/L3 overdrive into clipping: a piezo is nearly deaf below ~1 kHz, and the
// harmonics of a squared-off tone land where it is loud.
static const uint16 spk_amp_tab[4] = { 24, 64, 160, 400 };

// =========================================================================================
// Core 0 side
// =========================================================================================

// Append one segment to the playing sequence (core 1 picks it up when it gets there)
// When the queued sound ends (core 0's estimate: segments play back to back from when
// they're queued). Lets the modem hold result codes until the sound has played.
static uint32 spk_end_ms = 0;

static void spk_add(uint16 f1, uint16 f2, uint16 ms, uint8 noise = 0) {
    uint8 n = spk_len;
    if (n >= SPK_MAXSEG) return;
    uint32 now = millis();
    if ((int32)(spk_end_ms - now) < 0) spk_end_ms = now;
    spk_end_ms += ms;
    spk_seq[n].f1 = f1; spk_seq[n].f2 = f2; spk_seq[n].ms = ms; spk_seq[n].noise = noise;
    __dmb();
    spk_len = n + 1;
}

// Throw away whatever is playing and start an empty sequence
static void spk_restart() {
    spk_end_ms = millis();
    spk_len = 0;
    __dmb();
    spk_gen = spk_gen + 1;
    spk_amp = spk_amp_tab[spk_level & 3];
    __dmb();
}

void speaker_stop() { spk_restart(); }
bool speaker_playing() { return (int32)(spk_end_ms - millis()) > 0; }

void speaker_set_mode(uint8 m)  { spk_mode  = (m > 3) ? 3 : m; if (spk_mode == 0) speaker_stop(); }
void speaker_set_level(uint8 l) { spk_level = (l > 3) ? 3 : l; spk_amp = spk_amp_tab[spk_level]; }
void speaker_defaults()         { spk_mode = 1; spk_level = 2; spk_amp = spk_amp_tab[2]; }

// DTMF for one dial-string character. Letters use the phone keypad (ABC=2 … WXYZ=9),
// '.' → '*', ':' → '#'. Returns false for characters that aren't dialled.
static bool spk_dtmf(char c, uint16 &lo, uint16 &hi) {
    static const uint16 row[4] = { 697, 770, 852, 941 };
    static const uint16 col[3] = { 1209, 1336, 1477 };
    static const char   kp[]   = "22233344455566677778889999";   // A..Z
    if (c >= 'a' && c <= 'z') c -= 32;
    if (c >= 'A' && c <= 'Z') c = kp[c - 'A'];
    int r, k;
    if (c >= '1' && c <= '9') { r = (c - '1') / 3; k = (c - '1') % 3; }
    else if (c == '0')             { r = 3; k = 1; }
    else if (c == '*' || c == '.') { r = 3; k = 0; }
    else if (c == '#' || c == ':') { r = 3; k = 2; }
    else return false;
    lo = row[r]; hi = col[k];
    return true;
}

// ATD: dial tone, then a DTMF tone per character of the destination
void speaker_dial(const char *dest) {
    spk_restart();
    if (spk_mode == 0 || spk_mode == 3) return;
    spk_add(350, 440, 700);                      // dial tone
    spk_add(0, 0, 150);
    uint8 digits = 0;
    for (const char *p = dest; *p && digits < 24; p++) {
        uint16 lo, hi;
        if (!spk_dtmf(*p, lo, hi)) continue;
        spk_add(lo, hi, 70);
        spk_add(0, 0, 50);
        digits++;
    }
    spk_add(0, 0, 250);
}

// Connected: answer tone, then a burst of "training" hiss and carrier warble.
// Appended, so it follows the dial sequence that is still playing.
void speaker_handshake() {
    if (spk_mode == 0) return;
    if (spk_mode == 3) spk_restart();
    spk_add(2100, 0,    900);                    // answer tone
    spk_add(0,    0,     75);
    spk_add(1200, 2400, 250, 40);
    spk_add(0,    0,    300, 255);               // scrambled-data hiss
    spk_add(1650, 1850, 200, 120);
    spk_add(0,    0,    600, 255);
    spk_add(1800, 0,    150, 160);
}

// Dial failed: busy signal
void speaker_busy() {
    if (spk_mode == 0) return;
    if (spk_mode == 3) spk_restart();
    for (uint8 i = 0; i < 3; i++) { spk_add(480, 620, 500); spk_add(0, 0, 500); }
}

// Power-on self test: two short beeps (low, high). Ignores ATM — it's a hardware check.
void speaker_selftest() {
    spk_restart();
    spk_add(1000, 0, 120);
    spk_add(0,    0,  60);
    spk_add(1500, 0, 120);
}

// Incoming call: one ring burst (called on every RING result)
void speaker_ring() {
    if (spk_mode == 0) return;
    spk_restart();
    spk_add(440, 480, 1200);
}

// =========================================================================================
// Core 1 side — call speaker_core1_setup() from setup1(), speaker_core1_run() from loop1()
// =========================================================================================

static int8  spk_sine[256];
static uint  spk_slice;

void speaker_core1_setup() {
    for (int i = 0; i < 256; i++) spk_sine[i] = (int8)lrintf(127.0f * sinf(i * (2.0f * (float)M_PI / 256.0f)));
    gpio_set_function(SPEAKER_PIN, GPIO_FUNC_PWM);
    spk_slice = pwm_gpio_to_slice_num(SPEAKER_PIN);
    pwm_set_clkdiv(spk_slice, 1.0f);
    pwm_set_wrap(spk_slice, 255);                // 8-bit, sysclk/256 carrier
    pwm_set_gpio_level(SPEAKER_PIN, 0);
    gpio_set_drive_strength(SPEAKER_PIN, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_slew_rate(SPEAKER_PIN, GPIO_SLEW_RATE_FAST);
    pwm_set_enabled(spk_slice, true);
}

// phase increment = f * 2^32 / SPK_RATE = f * 274877.9 (≤0.00003% error, no division)
static inline uint32 spk_inc(uint16 f) { return (uint32)f * 274878u; }

// Never returns. Runs from RAM and touches only RAM + peripheral registers, so core 1 does
// not compete with core 0 (the Z80 emulator) for the flash XIP cache. Per-sample maths is
// shifts/multiplies only (no library division calls, which may live in flash).
void __not_in_flash_func(speaker_core1_run)() {
    uint32 next_us = time_us_32();
    uint32 my_gen  = spk_gen;
    uint8  idx     = 0;
    uint32 remain  = 0;                 // samples left in current segment
    uint32 ph1 = 0, ph2 = 0, inc1 = 0, inc2 = 0;
    int32  nmix = 0, tmix = 256;        // noise / tone mix, out of 256
    bool   tone2 = false, noise = false, active = false;
    uint32 lfsr = 0xACE1u;

    for (;;) {
        uint32 now = time_us_32();
        if ((int32)(now - next_us) < 0) continue;   // wait for the next sample slot
        next_us += SPK_US;
        if ((int32)(now - next_us) > 1000) next_us = now + SPK_US;   // fell behind: resync

        if (spk_gen != my_gen) { my_gen = spk_gen; idx = 0; remain = 0; }

        if (remain == 0) {
            if (idx < spk_len) {
                __dmb();
                spk_seg_t sg = spk_seq[idx++];
                remain = (uint32)sg.ms * (SPK_RATE / 125u) / 8u;     // ms → samples, no division call
                inc1   = sg.f1 ? spk_inc(sg.f1) : 0;
                inc2   = sg.f2 ? spk_inc(sg.f2) : 0;
                tone2  = sg.f2 != 0;
                noise  = sg.noise != 0;
                nmix   = sg.noise + (sg.noise >> 7);                  // 0..256
                tmix   = inc1 ? 256 - nmix : 0;
                active = true;
            } else {
                if (active) { pwm_set_gpio_level(SPEAKER_PIN, 0); active = false; }
                continue;
            }
        }
        remain--;

        int32 v = 0;
        if (inc1) { ph1 += inc1; v = spk_sine[ph1 >> 24]; }
        if (tone2) { ph2 += inc2; v = (v + spk_sine[ph2 >> 24]) >> 1; }
        if (noise) {
            lfsr = (lfsr >> 1) ^ (-(int32)(lfsr & 1u) & 0xB400u);   // 16-bit Galois LFSR
            int32 n = (int32)(lfsr & 0xFF) - 128;
            v = (v * tmix + n * nmix) >> 8;
        }
        v = (v * (int32)spk_amp) >> 7;
        if (v > 127) v = 127; else if (v < -128) v = -128;
        pwm_set_gpio_level(SPEAKER_PIN, (uint16)(128 + v));
    }
}

#endif // USE_SPEAKER
#endif // SPEAKER_H
