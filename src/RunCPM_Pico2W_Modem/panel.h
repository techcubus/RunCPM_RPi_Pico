#ifndef PANEL_H
#define PANEL_H

// =========================================================================================
// panel.h — Hayes-style modem front-panel LEDs
//
//   LED  GPIO  pin  meaning
//   MR    2     4   Modem Ready      — WiFi connected, modem in service
//   AA    3     5   Auto Answer      — S0 > 0; blinks while an incoming call is ringing
//   CD    4     6   Carrier Detect   — TCP connection up (also while escaped to command mode)
//   OH    5     7   Off Hook         — dialing or connected
//   RD    6     9   Receive Data     — modem → CP/M activity (results, echo, remote data)
//   SD    7    10   Send Data        — CP/M → modem activity
//
// Wiring: GPIO → ~330 Ω → LED anode, LED cathode → GND (pin 8 is GND, between OH and RD).
// Active high. Change pins with the PANEL_* defines.
//
// Core 0 only records events (cheap stores); modem_panel_tick() in modem.h works out the
// steady states and calls panel_show() at most every 20 ms.
// =========================================================================================

#ifdef USE_PANEL

#include <hardware/gpio.h>

#ifndef PANEL_MR
#define PANEL_MR 2
#define PANEL_AA 3
#define PANEL_CD 4
#define PANEL_OH 5
#define PANEL_RD 6
#define PANEL_SD 7
#endif
#define PANEL_ACT_MS 60     // RD/SD stay lit this long after each byte

static const uint8 panel_pins[6] = { PANEL_MR, PANEL_AA, PANEL_CD, PANEL_OH, PANEL_RD, PANEL_SD };

static uint32 panel_rd_ms = 0, panel_sd_ms = 0;
static bool   panel_rd_any = false, panel_sd_any = false;

// Called per byte — keep these trivial
static inline void panel_rd() { panel_rd_ms = millis(); panel_rd_any = true; }
static inline void panel_sd() { panel_sd_ms = millis(); panel_sd_any = true; }

static inline void panel_set(uint8 pin, bool on) { gpio_put(pin, on); }

// Light OH immediately (used before a blocking TCP connect, when no tick will run)
static inline void panel_offhook(bool on) { panel_set(PANEL_OH, on); }

void panel_init() {
    for (uint8 i = 0; i < 6; i++) {
        gpio_init(panel_pins[i]);
        gpio_set_dir(panel_pins[i], GPIO_OUT);
        gpio_put(panel_pins[i], 1);             // lamp test: all on…
    }
    delay(300);
    for (uint8 i = 0; i < 6; i++) {             // …then off one by one, left to right
        gpio_put(panel_pins[i], 0);
        delay(60);
    }
}

void panel_show(bool mr, bool aa, bool cd, bool oh, bool ringing) {
    uint32 now = millis();
    if (ringing) aa = ((now / 250) & 1) != 0;    // blink AA at 2 Hz while ringing
    panel_set(PANEL_MR, mr);
    panel_set(PANEL_AA, aa);
    panel_set(PANEL_CD, cd);
    panel_set(PANEL_OH, oh);
    bool rd = panel_rd_any && (now - panel_rd_ms) < PANEL_ACT_MS;
    bool sd = panel_sd_any && (now - panel_sd_ms) < PANEL_ACT_MS;
    panel_set(PANEL_RD, rd);
    panel_set(PANEL_SD, sd);
    if (!rd) panel_rd_any = false;               // avoid millis() wrap re-lighting after 49 days
    if (!sd) panel_sd_any = false;
}

#endif // USE_PANEL
#endif // PANEL_H
