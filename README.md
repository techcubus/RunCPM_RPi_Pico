# RunCPM Pico W WiFi Modem

A personal hobby fork of [guidol70/RunCPM_RPi_Pico](https://github.com/guidol70/RunCPM_RPi_Pico)
that adds a Hayes-style WiFi modem to RunCPM on the Pico W / Pico 2 W.
No warranty, no support, no promises. Free for anyone to use, copy, break, or improve.

Original README: [original_readme.md](original_readme.md)

## Changes from upstream

- New sketch `src/RunCPM_Pico2W_Modem/`, builds for Pico W (`rpipicow`) and Pico 2 W (`rpipico2w`); board picked from the FQBN.
- `modem.h`: AT command modem over WiFi TCP (dial out, listen/answer incoming, `+++` escape).
- Modem reachable two ways:
  - CP/M AUX device: BIOS `AUXOUT` / `READER` / `AUXIST` (BDOS fn 3/4).
  - Virtual 8250 UART at I/O port `0x80`: `+0` data, `+5` LSR (DR/THRE/TEMT), `+6` MSR (bit 7 = DCD).
- WiFi credentials read from `MODEM.CFG` on the SD card root.
- `tools/MODEM.COM` (+ `MODEM.ASM`, `make_modem_com.py`): tiny console↔modem bridge for testing.
- Debug output on hardware UART0 (GPIO0 TX / GPIO1 RX, 115200), separate from the CP/M console.
- Fixes for USB-serial and WiFi-polling stalls.
- Prebuilt images: `RunCPM_PicoW_Modem.uf2`, `RunCPM_Pico2W_Modem.uf2`.

## Setup

`MODEM.CFG` in the SD card root:

```
SSID=yournetwork
PASS=yourpassword
LISTEN=23
```

`LISTEN` is the incoming TCP port (1–65535, 0 = off). Change it at runtime with `ATS14=port`.

Build: `arduino-cli compile --fqbn rp2040:rp2040:rpipicow src/RunCPM_Pico2W_Modem`
(or flash a `.uf2` via BOOTSEL).

## AT commands

| Command | Action |
|---|---|
| `AT` | OK |
| `ATDT host:port` | Connect TCP (port defaults to 23); `ATDP`/`ATD` also work |
| `ATA` | Answer incoming connection |
| `ATH` / `ATH0` | Hang up |
| `ATO` | Return to data mode |
| `+++` | Escape to command mode (1 s guard time, connection stays open; the first `++` reach the remote, as on a real modem) |
| `ATE0` / `ATE1` | Echo off / on |
| `ATQ0` / `ATQ1` | Result codes on / off |
| `ATV0` / `ATV1` | Numeric / verbose result codes |
| `ATI` / `ATI1` | Identify / version |
| `ATZ`, `AT&F` | Reset settings |
| `ATSn=v`, `ATSn?` | Set / read S-register |
| `AT+W?` | WiFi status |
| `AT+W$` | IP address |
| `AT+W#` | MAC address |
| `AT+W=ssid,pass` | Join a network |
| `AT+W+` / `AT+W-` | WiFi reconnect / disconnect |
| `ATB ATL ATM ATX ATY AT&C AT&D AT&K AT&W` | Accepted, no effect |

S-registers: `S0` auto-answer rings (0 = off), `S2` escape char, `S12` guard time (20 ms units),
`S14` listen port (16-bit, takes effect immediately), `S15` telnet mode (0 = raw).

## Demo

Run `MODEM` at the `A0>` prompt. Ctrl-C exits.

Outgoing: on a PC on the same network run `nc -l 2323`, then in CP/M:

```
A0>MODEM
AT+W$
192.168.1.127
OK
ATDT 192.168.1.10:2323
Dialing          [192.168.1.10:2323] OK
CONNECT
hello            <- typed text now appears in nc, and back
                 <- pause 1 s, type +++, pause 1 s
OK
ATH
NO CARRIER
OK
```

Incoming: from the PC run `telnet 192.168.1.127`. CP/M prints `RING`; type `ATA` to answer
(or set `ATS0=1` to auto-answer):

```
RING
ATA
CONNECT
hi from telnet   <- typed on the PC
back at you      <- typed in CP/M, shows in telnet
```

Both directions and auto-answer were tested on a Pico W.
