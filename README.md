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
  - Emulated serial chip on I/O ports: 8250/16550, 6850 ACIA, 8251 USART or Z80 SIO (`UART=` / `AT+U=`).
- WiFi credentials read from `MODEM.CFG` on the SD card root.
- Modem speaker on GPIO 15: dial tone, DTMF, handshake, busy and ring sounds; `ATM` / `ATL`.
- Front-panel LEDs MR / AA / CD / OH / RD / SD on GPIO 2–7.
- Printer spooler: each CP/M print job (`LST:`) becomes its own file `P/0/JOBnnnn.PRN`.
- `tools/MODEM.COM` (+ `MODEM.ASM`, `make_modem_com.py`): tiny full-duplex terminal for the modem.
- Debug output on hardware UART0 (GPIO0 TX / GPIO1 RX, 115200), separate from the CP/M console.
- Fixes for USB-serial and WiFi-polling stalls.
- Prebuilt images: `RunCPM_PicoW_Modem.uf2`, `RunCPM_Pico2W_Modem.uf2`.

## Setup

`MODEM.CFG` in the SD card root:

```
SSID=yournetwork
PASS=yourpassword
LISTEN=23
UART=8250,80
```

`LISTEN` is the incoming TCP port (1–65535, 0 = off). Change it at runtime with `ATS14=port`.
`UART` picks the emulated serial chip (see below); default `8250,80`.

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
| `ATM0`–`ATM3` | Speaker off / on / on / off while dialing |
| `ATL0`–`ATL3` | Speaker volume (default `ATL2`) |
| `AT+U?` / `AT+U=chip,port[,port2]` | Show / change the emulated serial chip |
| `AT&D0` / `AT&D2` | Ignore DTR (default) / hang up when the program drops DTR |
| `ATB ATX ATY AT&C AT&K AT&W` | Accepted, no effect |

S-registers: `S0` auto-answer rings (0 = off), `S2` escape char, `S12` guard time (20 ms units),
`S14` listen port (16-bit, takes effect immediately), `S15` telnet: 0 = auto (default), 1 = on, 2 = raw.

Telnet: in auto mode the modem handles telnet negotiation when the remote's first byte is a
telnet command (IAC), so `ATDT` to a telnet server or BBS gets straight to its login prompt.
It accepts ECHO / SGA / BINARY, refuses other options, strips IAC sequences, doubles sent 0xFF
and sends CR as CR NUL. Plain TCP peers stay raw.

## Serial chip emulation

Programs that drive a serial chip directly (MEX, IMP, MODEM7, BYE, home-grown terminals) talk to an
emulated chip on I/O ports; bytes go to the same modem. Pick one with `UART=` in `MODEM.CFG` or
`AT+U=` at runtime (ports in hex):

| Chip | Setting | Ports |
|---|---|---|
| 8250 / 16550 | `8250,80` (default) | base+0…+7: RBR/THR IER IIR/FCR LCR MCR LSR MSR SCR |
| 6850 ACIA | `6850,12` | control/status, data = port+1 (e.g. Altair 88-2SIO port B) |
| 8251 USART | `8251,20` | data, control/status = port+1 |
| Z80 SIO/DART | `SIO,40,42` | data, control (default port+2); one channel |
| none | `OFF` | BIOS AUX only |

Give a second port to override the default layout, e.g. `6850,10,11`. Signals: DCD = connected,
CTS = modem can take a byte, DSR = modem ready, RI = ringing (8251 has no DCD pin, so DSR = carrier).
The program's RTS pauses incoming data (flow control); dropping DTR hangs up with `AT&D2`.

## Speaker

Passive piezo (or a small speaker through a transistor) between **GPIO 15 (pin 20)** and GND.
Active buzzers won't work. Change the pin with `SPEAKER_PIN` in `speaker.h`.

`ATD` plays dial tone and a DTMF tone per character of the address (letters use the phone keypad,
`.` = `*`, `:` = `#`), then the answer tone and handshake hiss on `CONNECT`, or a busy signal on
`NO ANSWER`. Incoming calls ring; `ATA` plays the handshake. Like a real modem, `CONNECT` / `NO ANSWER`
arrive only after the sound ends (carrier and remote data are held until then); any key skips ahead.
With `ATM0` results are immediate. Sound runs on core 1, so it never slows the Z80.
`ATL2`/`ATL3` overdrive into clipping, which a piezo needs to be heard on the low tones.

## Front panel

LEDs (each through ~330 Ω to GND) on GPIO 2–7; pin 8 is GND:

| LED | GPIO (pin) | Lit when |
|---|---|---|
| MR | 2 (4) | Modem ready: WiFi up |
| AA | 3 (5) | Auto-answer on (`ATS0=n`); blinks while ringing |
| CD | 4 (6) | Connected (also while escaped with `+++`) |
| OH | 5 (7) | Off hook: dialing or connected |
| RD | 6 (9) | Data modem → CP/M |
| SD | 7 (10) | Data CP/M → modem |

All six light briefly at boot as a lamp test, while the speaker beeps twice (low, high). Pins are set in `panel.h`.

## Printer

Anything sent to `LST:` (BDOS fn 5 or BIOS `LIST`) is spooled to drive `P:` user 0,
one file per job: `JOB0001.PRN`, `JOB0002.PRN`, ... A job ends when the program exits
or after 5 s with no printer output. Numbering continues after reboot.

```
A0>PIP LST:=MODEM.ASM
A0>MBASIC
LPRINT "HELLO"
SYSTEM
A0>DIR P:
P: JOB0001  PRN  |  JOB0002  PRN
A0>TYPE P:JOB0002.PRN
HELLO
```

On a PC the jobs are plain files in `P/0/` on the card.

## Demo

Run `MODEM` at the `A0>` prompt. It is full duplex (no local echo: the modem echoes commands,
the remote echoes data). Ctrl-] exits to CP/M; Ctrl-C is sent to the remote.

Outgoing: on a PC on the same network run `nc -l 2323` (traditional netcat: `nc -l -p 2323`), then in CP/M:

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

Both directions, auto-answer, and dialing a Linux telnetd (to its login prompt) were tested on a Pico W.
All four emulated chips were tested with a port-I/O terminal: AT, dial, data both ways, carrier
status bits, DTR hang-up, and 8250 RTS flow control.

## Possible future features

Ideas, not implemented:

- **More LEDs**: one WS2812 RGB LED as a single-pin alternative to the panel; 8250 MCR OUT1/OUT2 so
  CP/M programs can drive LEDs too.
- **Bell**: console BEL (0x07) beeps the speaker.
- **Second UART (UART1)**: real RS-232 port (MAX3232) so a vintage computer can use the Pico as a
  WiFi modem, with real RTS/CTS/DCD/RI lines; or a serial printer / punch / reader.
- **Printer targets**: `LST=DIR | VFD | BOTH | TCP` — scroll print output on a serial VFD
  (Noritake CU / Futaba / pole display on UART1 TX), or send jobs to a network printer on raw port 9100.
- **VFD or OLED status panel**: IP, modem state, remote host, byte counts.
