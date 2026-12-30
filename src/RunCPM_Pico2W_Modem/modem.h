#ifndef MODEM_H
#define MODEM_H

// =========================================================================================
// modem.h — WiFi AT modem engine for RunCPM on Pico 2 W
//
// Provides a Hayes-compatible AT command interface over WiFi TCP for CP/M programs.
// Two access paths from the Z80 side, both routing through the same engine:
//
//   1. BIOS AUX device  (B_AUXOUT / B_READER / B_AUXIST / B_AUXOST in cpm.h)
//      Portable path — works with programs using BDOS functions 3 & 4.
//
//   2. Emulated serial chip on I/O ports (uart.h: 8250 / 6850 / 8251 / Z80 SIO)
//      Direct port path — for MODEM7/MEX/IMP/BYE and programs that drive a UART.
//      Chosen with UART= in MODEM.CFG or AT+U=; default 8250 at UART_BASE (0x80).
//
// State machine:
//   MODEM_OFFLINE  — WiFi not connected
//   MODEM_COMMAND  — AT command mode
//   MODEM_ONLINE   — data mode, transparent TCP byte forwarding
//   MODEM_RINGING  — incoming TCP connection waiting for ATA or auto-answer
//
// Call order in main sketch:
//   modem_init()   — from setup(), after SD card is ready
//   modem_update() — from _Bios() entry, keeps state machine alive between Z80 calls
// =========================================================================================

// WiFi.h is included in the .ino before this header.
// globals.h types (uint8, uint16, uint32 ...) and UART_BASE are available.
// console.h (_putcon, _puts) is available.

// -----------------------------------------------------------------------------------------
// Modem state
// -----------------------------------------------------------------------------------------
typedef enum {
    MODEM_OFFLINE = 0,
    MODEM_COMMAND = 1,
    MODEM_ONLINE  = 2,
    MODEM_RINGING = 3
} ModemState;

static ModemState modem_state = MODEM_OFFLINE;

// Active TCP connection (outgoing or accepted incoming)
static WiFiClient modem_client;

// Incoming connection server
static WiFiServer *modem_server   = NULL;
static uint16     modem_listen_port = 23;  // ATS14 / MODEM.CFG LISTEN= (0 = off); 16-bit, not in s_reg

// Pending incoming client (held in RINGING state until ATA or auto-answer)
static WiFiClient modem_pending;

// -----------------------------------------------------------------------------------------
// S-registers
// -----------------------------------------------------------------------------------------
#define SREG_COUNT    64

static uint8 s_reg[SREG_COUNT];

#define S_AUTOANSWER   0   // rings before auto-answer (0 = off)
#define S_RINGCOUNT    1   // ring counter (read-only in practice)
#define S_ESCAPE       2   // escape character ASCII code (default '+' = 43)
#define S_CR           3   // carriage return ASCII code (default 13)
#define S_LF           4   // line feed ASCII code (default 10)
#define S_BS           5   // backspace ASCII code (default 8)
#define S_GUARDTIME   12   // +++ guard time in 20 ms units (default 50 = 1 s)
#define S_LISTENPORT  14   // TCP port to listen on (0 = disabled, default 23) — backed by modem_listen_port
#define S_TELNET      15   // telnet: 0=auto (default: on if remote's first byte is IAC), 1=on, 2=raw

// -----------------------------------------------------------------------------------------
// Settings (AT command controlled)
// -----------------------------------------------------------------------------------------
static bool modem_echo    = true;   // ATE1 — echo command characters
static bool modem_quiet   = false;  // ATQ0 — send result codes
static bool modem_verbose = true;   // ATV1 — verbose result codes (vs numeric)
static uint8 modem_amp_d  = 0;      // AT&D — 0 ignore DTR, 2 hang up on DTR drop

// -----------------------------------------------------------------------------------------
// WiFi credentials (loaded from MODEM.CFG on SD card)
// -----------------------------------------------------------------------------------------
static char modem_ssid[64];
static char modem_pass[64];

// -----------------------------------------------------------------------------------------
// AT command input buffer
// -----------------------------------------------------------------------------------------
#define CMD_BUF_SIZE 81

static char  cmd_buf[CMD_BUF_SIZE];   // current command being typed
static uint8 cmd_len = 0;
static char  last_cmd[CMD_BUF_SIZE];  // saved for A/ repeat

// -----------------------------------------------------------------------------------------
// RX ring buffer — holds bytes received from TCP waiting for Z80 to read
// -----------------------------------------------------------------------------------------
#define MODEM_RX_BUFSIZE 256

static uint8  rx_buf[MODEM_RX_BUFSIZE];
static uint16 rx_head = 0;
static uint16 rx_tail = 0;

// Number of bytes currently in the ring buffer.
// NOTE: head/tail are kept in [0, MODEM_RX_BUFSIZE-1] by % MODEM_RX_BUFSIZE.
// Correct occupancy formula: (tail - head + SIZE) % SIZE  (NOT (tail-head)&(SIZE-1),
// which gives a wrong result when tail has wrapped past head).
static inline uint16 rx_count()        { return (rx_tail - rx_head + MODEM_RX_BUFSIZE) % MODEM_RX_BUFSIZE; }
static inline bool   rx_empty()        { return rx_head == rx_tail; }
static inline bool   rx_full()         { return ((rx_tail + 1) % MODEM_RX_BUFSIZE) == rx_head; }
static inline void   rx_push(uint8 ch) { if (!rx_full())  { rx_buf[rx_tail] = ch; rx_tail = (rx_tail + 1) % MODEM_RX_BUFSIZE; } }
static inline uint8  rx_pop()          { uint8 ch = rx_buf[rx_head]; rx_head = (rx_head + 1) % MODEM_RX_BUFSIZE; return ch; }

// -----------------------------------------------------------------------------------------
// +++ escape sequence state
// -----------------------------------------------------------------------------------------
static uint8  escape_count      = 0;
static uint32 escape_last_ms    = 0;
static uint32 online_last_tx_ms = 0;  // timestamp of last byte sent by Z80 in data mode

// -----------------------------------------------------------------------------------------
// Telnet (RFC 854) — minimal client/server option handling, per connection (S15)
//   Accepts ECHO, SGA and BINARY; refuses every other option, so servers fall back to a
//   plain NVT and show their login / BBS prompt. IAC sequences are stripped from received
//   data; sent 0xFF is doubled and CR becomes CR NUL (unless BINARY was agreed).
// -----------------------------------------------------------------------------------------
#define TN_IAC  255
#define TN_DONT 254
#define TN_DO   253
#define TN_WONT 252
#define TN_WILL 251
#define TN_SB   250
#define TN_SE   240
#define TN_OPT_BINARY 0
#define TN_OPT_ECHO   1
#define TN_OPT_SGA    3

enum { TN_DATA, TN_GOT_IAC, TN_GOT_CMD, TN_IN_SB, TN_SB_IAC };
static uint8 tn_on       = 0;     // 0 = raw, 1 = telnet, 2 = undecided (auto, no data yet)
static uint8 tn_state    = TN_DATA;
static uint8 tn_cmd      = 0;
static bool  tn_bin_out  = false; // we agreed to send BINARY
static bool  tn_last_cr  = false; // previous received byte was CR (drop a following NUL)
static uint8 tn_answered[32];     // bit per option: already replied (prevents negotiation loops)

static void telnet_reset() {
    uint8 m = s_reg[S_TELNET];
    tn_on      = (m == 1) ? 1 : (m == 2) ? 0 : 2;
    tn_state   = TN_DATA;
    tn_bin_out = false;
    tn_last_cr = false;
    memset(tn_answered, 0, sizeof(tn_answered));
}

static void tn_send3(uint8 cmd, uint8 opt) {
    uint8 b[3] = { TN_IAC, cmd, opt };
    modem_client.write(b, 3);
}

// Answer one DO/DONT/WILL/WONT
static void tn_option(uint8 cmd, uint8 opt) {
    bool accept = (opt == TN_OPT_ECHO || opt == TN_OPT_SGA || opt == TN_OPT_BINARY);
    uint8 bit = (uint8)(1u << (opt & 7));
    if (cmd == TN_DO || cmd == TN_WILL) {
        if (tn_answered[opt >> 3] & bit) return;
        tn_answered[opt >> 3] |= bit;
        if (cmd == TN_DO) {
            if (opt == TN_OPT_ECHO) accept = false;          // we never echo for the remote
            tn_send3(accept ? TN_WILL : TN_WONT, opt);
            if (accept && opt == TN_OPT_BINARY) tn_bin_out = true;
        } else {
            tn_send3(accept ? TN_DO : TN_DONT, opt);
        }
    } else {                                                  // DONT / WONT
        if (cmd == TN_DONT && opt == TN_OPT_BINARY) tn_bin_out = false;
        tn_answered[opt >> 3] &= (uint8)~bit;                 // allow renegotiation later
    }
}

// Feed one received byte through the telnet filter; pushes data bytes to rx_buf
static void telnet_rx(uint8 c) {
    if (tn_on == 2) tn_on = (c == TN_IAC) ? 1 : 0;           // auto: decide on first byte
    if (!tn_on) { rx_push(c); return; }

    switch (tn_state) {
    case TN_DATA:
        if (c == TN_IAC) { tn_state = TN_GOT_IAC; return; }
        if (tn_last_cr && c == 0) { tn_last_cr = false; return; }   // CR NUL → CR
        tn_last_cr = (c == '\r');
        rx_push(c);
        return;
    case TN_GOT_IAC:
        if (c == TN_IAC) { rx_push(TN_IAC); tn_state = TN_DATA; return; }   // escaped 0xFF
        if (c >= TN_WILL && c <= TN_DONT) { tn_cmd = c; tn_state = TN_GOT_CMD; return; }
        tn_state = (c == TN_SB) ? TN_IN_SB : TN_DATA;          // NOP, GA, AYT, ... ignored
        return;
    case TN_GOT_CMD:
        tn_option(tn_cmd, c);
        tn_state = TN_DATA;
        return;
    case TN_IN_SB:
        if (c == TN_IAC) tn_state = TN_SB_IAC;                 // subnegotiation: skip
        return;
    case TN_SB_IAC:
        tn_state = (c == TN_SE) ? TN_DATA : TN_IN_SB;
        return;
    }
}

// Send one byte from the Z80 to the remote, with telnet escaping when active
static void telnet_tx(uint8 c) {
    if (tn_on == 1) {
        if (c == TN_IAC) { uint8 b[2] = { TN_IAC, TN_IAC }; modem_client.write(b, 2); return; }
        if (c == '\r' && !tn_bin_out) { uint8 b[2] = { '\r', 0 }; modem_client.write(b, 2); return; }
    }
    modem_client.write(c);
}

// -----------------------------------------------------------------------------------------
// Result code strings
// -----------------------------------------------------------------------------------------
#define RC_OK          "OK"
#define RC_CONNECT     "CONNECT"
#define RC_RING        "RING"
#define RC_NO_CARRIER  "NO CARRIER"
#define RC_ERROR       "ERROR"
#define RC_NO_DIALTONE "NO DIALTONE"
#define RC_BUSY        "BUSY"
#define RC_NO_ANSWER   "NO ANSWER"

// -----------------------------------------------------------------------------------------
// Forward declarations
// -----------------------------------------------------------------------------------------
static void modem_response(const char *msg);
static void modem_hangup(bool send_no_carrier);
static void modem_enter_command_mode();
static void modem_process_command();
static void modem_dial(const char *dest);

// =========================================================================================
// Internal helpers
// =========================================================================================

// Push a string into the Z80-readable AUX RX buffer so CP/M programs receive it
// via B_READER / port 0x80.
// NOTE: Do NOT also call _putch() here — CP/M programs (MODEM.COM etc.) read these
// bytes from rx_buf and output them via BDOS fn 2 themselves.  Calling _putch()
// here as well causes double output and garbled terminal display.
static void modem_to_rx(const char *s) {
    while (*s) {
        if (!rx_full()) rx_push((uint8)*s);
        s++;
    }
}

// Send a result code to the Z80 (AUX RX buffer), respecting ATV / ATQ
static void modem_response(const char *msg) {
    if (modem_quiet) return;
    if (modem_verbose) {
        modem_to_rx("\r\n"); modem_to_rx(msg); modem_to_rx("\r\n");
    } else {
        // Numeric equivalents
        if      (strcmp(msg, RC_OK)         == 0) modem_to_rx("0\r");
        else if (strcmp(msg, RC_CONNECT)    == 0) modem_to_rx("1\r");
        else if (strcmp(msg, RC_RING)       == 0) modem_to_rx("2\r");
        else if (strcmp(msg, RC_NO_CARRIER) == 0) modem_to_rx("3\r");
        else if (strcmp(msg, RC_ERROR)      == 0) modem_to_rx("4\r");
        else if (strcmp(msg, RC_NO_ANSWER)  == 0) modem_to_rx("8\r");
        else { modem_to_rx(msg); modem_to_rx("\r"); }
    }
}

// A result code waiting for the speaker to finish (CONNECT after the handshake noise,
// NO ANSWER after the busy signal), as a real modem reports only once it's done.
// While one is held, TCP data stays queued and carrier (DCD / CD lamp) stays off.
static const char *held_rc = NULL;

static void modem_response_after_sound(const char *rc) {
#ifdef USE_SPEAKER
    if (speaker_playing()) { held_rc = rc; return; }
#endif
    modem_response(rc);
}

static void modem_release_held() {
    if (held_rc) { const char *rc = held_rc; held_rc = NULL; modem_response(rc); }
}

// Close TCP connection and return to command mode
static void modem_hangup(bool send_no_carrier) {
    held_rc = NULL;
#ifdef USE_SPEAKER
    speaker_stop();
#endif
    if (modem_client.connected()) modem_client.stop();
    modem_state   = MODEM_COMMAND;
    escape_count  = 0;
    if (send_no_carrier) modem_response(RC_NO_CARRIER);
}

// Escape from data mode to command mode (TCP stays open)
static void modem_enter_command_mode() {
    modem_state  = MODEM_COMMAND;
    escape_count = 0;
    modem_response(RC_OK);
}

// Open outgoing TCP connection — ATDT host:port
static void modem_dial(const char *dest) {
    if (WiFi.status() != WL_CONNECTED) {
        modem_response(RC_NO_DIALTONE);
        return;
    }
    if (modem_client.connected()) {
        modem_response(RC_BUSY);
        return;
    }

    // Parse "host:port" — port defaults to 23
    char host[128];
    strncpy(host, dest, 127);
    host[127] = 0;

    uint16 port = 23;
    char *colon = strrchr(host, ':');
    if (colon) {
        *colon = 0;
        port = (uint16)atoi(colon + 1);
        if (port == 0) port = 23;
    }

    if (host[0] == 0) { modem_response(RC_ERROR); return; }

    char portstr[8];
    snprintf(portstr, sizeof(portstr), "%u", port);
    _puts("\r\nDialing          [\e[1m");
    _puts(host); _puts(":"); _puts(portstr);
    _puts("\e[0m] ");

#ifdef USE_SPEAKER
    speaker_dial(dest);
#endif
#ifdef USE_PANEL
    panel_offhook(true);   // connect() blocks, so light OH now
#endif
    modem_client.setNoDelay(true);
    if (modem_client.connect(host, port)) {
        _puts("\e[1mOK\e[0m\r\n");
#ifdef USE_SPEAKER
        speaker_handshake();
#endif
        modem_state        = MODEM_ONLINE;
        online_last_tx_ms  = millis();
        escape_count       = 0;
        telnet_reset();
        modem_response_after_sound(RC_CONNECT);
    } else {
        _puts("\e[1mFAILED\e[0m\r\n");
#ifdef USE_SPEAKER
        speaker_busy();
#endif
        modem_response_after_sound(RC_NO_ANSWER);
    }
}

// (Re)start the incoming-connection listener on modem_listen_port (0 = off).
// Needs WiFi up; otherwise just records the port for modem_init.
static void modem_listen_restart() {
    if (modem_server) {
        modem_server->close();
        delete modem_server;
        modem_server = NULL;
    }
    if (modem_listen_port == 0 || WiFi.status() != WL_CONNECTED) return;
    modem_server = new WiFiServer(modem_listen_port);
    modem_server->begin();
}

// Parse and execute one AT command line (cmd_buf must be NUL-terminated, uppercase)
static void modem_process_command() {
    strncpy(last_cmd, cmd_buf, CMD_BUF_SIZE - 1);

    char *p = cmd_buf;

    // Must start with AT (already uppercased in modem_write)
    if (p[0] != 'A' || p[1] != 'T') { modem_response(RC_ERROR); return; }
    p += 2;

    // Bare AT → OK
    if (*p == 0) { modem_response(RC_OK); return; }

    bool ok = true;

    while (*p && ok) {
        char c = *p++;

        switch (c) {

        // Z / &F — reset to defaults
        case 'Z':
            modem_echo = true; modem_quiet = false; modem_verbose = true;
            s_reg[S_AUTOANSWER] = 0;
            s_reg[S_GUARDTIME]  = 50;
#ifdef USE_SPEAKER
            speaker_defaults();
#endif
            modem_response(RC_OK);
            return;

        // & prefix
        case '&': {
            char sub = *p++;
            switch (sub) {
            case 'C':   // &C — DCD mode (no-op: we control DCD via MSR bit 7)
                while (*p >= '0' && *p <= '9') p++;
                break;
            case 'D':   // &D0 ignore DTR (default), &D2 hang up when the UART's DTR drops
                modem_amp_d = (*p >= '0' && *p <= '9') ? (uint8)(*p - '0') : 0;
                while (*p >= '0' && *p <= '9') p++;
                break;
            case 'F':
                modem_echo = true; modem_quiet = false; modem_verbose = true;
#ifdef USE_SPEAKER
                speaker_defaults();
#endif
                break;
            case 'K':   // &K — flow control (no-op)
                while (*p >= '0' && *p <= '9') p++;
                break;
            case 'W':
                // TODO: write settings back to MODEM.CFG on SD card
                break;
            default:
                ok = false;
            }
            break;
        }

        // B — baud negotiation mode (no-op: we're TCP)
        case 'B':
            while (*p >= '0' && *p <= '9') p++;
            break;

        // E — echo
        case 'E':
            modem_echo = (*p != '0');
            if (*p == '0' || *p == '1') p++;
            break;

        // L — speaker volume 0..3 (ATL = ATL0)
        // M — speaker mode 0=off 1=on 2=on 3=off while dialing (ATM = ATM0)
        case 'L':
        case 'M': {
            uint8 n = 0;
            if (*p >= '0' && *p <= '9') n = (uint8)(*p - '0');
            while (*p >= '0' && *p <= '9') p++;
#ifdef USE_SPEAKER
            if (c == 'L') speaker_set_level(n); else speaker_set_mode(n);
#else
            (void)n;
#endif
            break;
        }

        // Q — quiet mode
        case 'Q':
            modem_quiet = (*p == '1');
            if (*p == '0' || *p == '1') p++;
            break;

        // V — verbose/numeric result codes
        case 'V':
            modem_verbose = (*p != '0');
            if (*p == '0' || *p == '1') p++;
            break;

        // X — result code level (no-op: we always send full word codes)
        case 'X':
            while (*p >= '0' && *p <= '9') p++;
            break;

        // Y — long-space disconnect (no-op)
        case 'Y':
            while (*p >= '0' && *p <= '9') p++;
            break;

        // I — identify
        case 'I':
            if (*p == '1') {
                p++;
                modem_to_rx("\r\nRunCPM v" VERSION " / " GL_REV "\r\n");
            } else {
                if (*p == '0') p++;
                modem_to_rx("\r\nRunCPM WiFi Modem\r\n");
            }
            break;

        // H — hang up
        case 'H':
            if (*p == '0' || *p == 0) {
                if (*p) p++;
                modem_hangup(modem_client.connected());
            }
            modem_response(RC_OK);
            return;

        // O — return to online data mode
        case 'O':
            if (*p == '0' || *p == 0) {
                if (*p) p++;
                if (modem_client.connected()) {
                    modem_state = MODEM_ONLINE;
                    modem_response(RC_CONNECT);
                } else {
                    modem_response(RC_NO_CARRIER);
                }
                return;
            }
            break;

        // A — answer incoming call
        case 'A':
            if (modem_state == MODEM_RINGING && modem_pending.connected()) {
                modem_client = modem_pending;
                modem_client.setNoDelay(true);
                modem_state       = MODEM_ONLINE;
                online_last_tx_ms = millis();
                escape_count      = 0;
                telnet_reset();
#ifdef USE_SPEAKER
                speaker_stop(); speaker_handshake();
#endif
                modem_response_after_sound(RC_CONNECT);
            } else {
                modem_response(RC_NO_CARRIER);
            }
            return;

        // D — dial (DT or DP, T/P prefix optional)
        case 'D':
            if (*p == 'T' || *p == 'P') p++;  // skip tone/pulse indicator
            while (*p == ' ') p++;             // skip leading spaces
            modem_dial(p);
            return;  // dial consumes rest of line

        // S — S-register access: Sn=val or Sn?
        case 'S': {
            uint16 reg = 0;
            while (*p >= '0' && *p <= '9') { if (reg < 1000) reg = reg * 10 + (uint16)(*p - '0'); p++; }
            if (reg >= SREG_COUNT) { ok = false; break; }

            if (*p == '=') {
                p++;
                uint32 val = 0;
                while (*p >= '0' && *p <= '9') { if (val < 100000) val = val * 10 + (uint32)(*p - '0'); p++; }
                if (reg == S_LISTENPORT) {
                    // 16-bit TCP port, applied immediately
                    if (val > 65535) { ok = false; break; }
                    modem_listen_port = (uint16)val;
                    modem_listen_restart();
                } else {
                    s_reg[reg] = (uint8)(val > 255 ? 255 : val);
                }
            } else if (*p == '?') {
                p++;
                char buf[10];
                snprintf(buf, sizeof(buf), "\r\n%u\r\n",
                         reg == S_LISTENPORT ? (unsigned)modem_listen_port : (unsigned)s_reg[reg]);
                modem_to_rx(buf);
            } else {
                ok = false;
            }
            break;
        }

        // + prefix — WiFi control (AT+W...)
        case '+': {
            if (*p == 'U') {               // AT+U? — show UART, AT+U=chip[,p1[,p2]] — set it
                p++;
                if (*p == '?') {
                    p++;
                    char d[40];
                    uart_describe(d, sizeof(d));
                    modem_to_rx("\r\n"); modem_to_rx(d); modem_to_rx("\r\n");
                } else if (*p == '=') {
                    p++;
                    ok = uart_config(p);
                    p += strlen(p);
                } else {
                    ok = false;
                }
                break;
            }
            if (*p != 'W') { ok = false; break; }
            p++;
            char sub = *p++;

            switch (sub) {
            case '?': {  // AT+W? — WiFi status
                switch (WiFi.status()) {
                case WL_IDLE_STATUS:     modem_to_rx("\r\nWIFI IDLE\r\n");            break;
                case WL_NO_SSID_AVAIL:  modem_to_rx("\r\nWIFI NO SSID\r\n");         break;
                case WL_CONNECTED:      modem_to_rx("\r\nWIFI CONNECTED\r\n");        break;
                case WL_CONNECT_FAILED: modem_to_rx("\r\nWIFI CONNECT FAILED\r\n");  break;
                case WL_CONNECTION_LOST:modem_to_rx("\r\nWIFI CONNECTION LOST\r\n"); break;
                case WL_DISCONNECTED:   modem_to_rx("\r\nWIFI DISCONNECTED\r\n");     break;
                default:                modem_to_rx("\r\nWIFI NOT STARTED\r\n");      break;
                }
                break;
            }
            case '$':  // AT+W$ — IP address
                modem_to_rx("\r\n");
                modem_to_rx(WiFi.localIP().toString().c_str());
                modem_to_rx("\r\n");
                break;
            case '#':  // AT+W# — MAC address
                modem_to_rx("\r\n");
                modem_to_rx(WiFi.macAddress().c_str());
                modem_to_rx("\r\n");
                break;
            case '+':  // AT+W+ — reconnect
                WiFi.begin(modem_ssid, modem_pass[0] ? modem_pass : NULL);
                break;
            case '-':  // AT+W- — disconnect
                WiFi.disconnect();
                break;
            case '=': {  // AT+W=ssid,password
                char *comma = strchr(p, ',');
                if (comma) {
                    *comma = 0;
                    strncpy(modem_ssid, p, 63);
                    strncpy(modem_pass, comma + 1, 63);
                    p = comma + 1 + strlen(comma + 1);
                } else {
                    strncpy(modem_ssid, p, 63);
                    modem_pass[0] = 0;
                    p += strlen(p);
                }
                WiFi.begin(modem_ssid, modem_pass[0] ? modem_pass : NULL);
                break;
            }
            default:
                ok = false;
            }
            break;
        }

        default:
            ok = false;
        }
    }

    modem_response(ok ? RC_OK : RC_ERROR);
}

// =========================================================================================
// Public interface — called from cpm.h and abstraction_arduino.h
// =========================================================================================

// True if a byte is waiting in the RX buffer for the Z80 to read
bool modem_rx_available() {
    return !rx_empty();
}

// Read one byte from the RX buffer (call only when modem_rx_available() is true)
uint8 modem_read() {
    if (rx_empty()) return 0x1a;  // ^Z — CP/M EOF
#ifdef USE_PANEL
    panel_rd();
#endif
    return rx_pop();
}

// True if the modem is ready to accept a TX byte from the Z80
bool modem_tx_ready() {
    if (modem_state == MODEM_ONLINE) return modem_client.connected();
    return true;  // command mode always accepts
}

// Z80 sends one byte to the modem (command or data mode)
void modem_write(uint8 ch) {
#ifdef USE_PANEL
    panel_sd();
#endif
    if (held_rc) {                    // key during the handshake / busy signal: skip the
#ifdef USE_SPEAKER                    // rest of the sound and report now (key is consumed)
        speaker_stop();
#endif
        modem_release_held();
        return;
    }
    if (modem_state == MODEM_ONLINE) {
        // ---- Data mode ----
        uint32 now      = millis();
        uint32 guard_ms = s_reg[S_GUARDTIME] * 20UL;

        if (ch == s_reg[S_ESCAPE]) {
            if (escape_count == 0 && (now - online_last_tx_ms) >= guard_ms) {
                // Sufficient silence before first + — start counting
                escape_count    = 1;
                escape_last_ms  = now;
            } else if (escape_count > 0 && (now - escape_last_ms) < guard_ms) {
                // Within guard window — keep counting
                escape_count++;
                escape_last_ms = now;
                if (escape_count >= 3) return;  // don't forward; wait for post-guard
            } else {
                escape_count = 0;
            }
        } else {
            escape_count = 0;
        }

        online_last_tx_ms = now;
        if (modem_client.connected()) telnet_tx(ch);

    } else if (modem_state == MODEM_COMMAND || modem_state == MODEM_RINGING) {
        // ---- Command mode (also while RINGING, so ATA can be typed) ----

        // Backspace
        if (ch == s_reg[S_BS] && cmd_len > 0) {
            cmd_len--;
            if (modem_echo) {
                rx_push(ch); rx_push(' '); rx_push(ch);   // back to Z80 via AUX RX
            }
            return;
        }

        // Carriage return — execute
        if (ch == s_reg[S_CR]) {
            cmd_buf[cmd_len] = 0;
            if (modem_echo) {
                rx_push('\r'); rx_push('\n');   // back to Z80
            }

            // A/ — repeat last command
            if (cmd_len >= 2 && cmd_buf[0] == 'A' && cmd_buf[1] == '/') {
                strncpy(cmd_buf, last_cmd, CMD_BUF_SIZE - 1);
                cmd_len = (uint8)strlen(cmd_buf);
            }

            if (cmd_len > 0) modem_process_command();
            cmd_len = 0;
            return;
        }

        if (ch == s_reg[S_LF]) return;  // ignore bare LF in command mode

        // Buffer the character — uppercase for AT parsing
        if (cmd_len < CMD_BUF_SIZE - 1) {
            cmd_buf[cmd_len++] = (ch >= 'a' && ch <= 'z') ? (ch - 32) : ch;
            if (modem_echo) {
                rx_push(ch);   // echo back to Z80 via AUX RX
            }
        }
    }
}

// Modem signals for the emulated UART (uart.h)
bool modem_dcd() {                    // carrier: TCP up (also while escaped to command mode)
    if (held_rc) return false;        // …but not until the handshake sound is over
    return modem_state == MODEM_ONLINE ||
           (modem_state == MODEM_COMMAND && modem_client.connected());
}
bool modem_dsr() { return modem_state != MODEM_OFFLINE; }        // modem ready
bool modem_ri()  {                                               // ring: 2 s on, 2 s off
    return modem_state == MODEM_RINGING && ((millis() / 2000) & 1) == 0;
}
void modem_dtr_drop() {               // UART dropped DTR
    if (modem_amp_d == 2 && modem_dcd()) modem_hangup(true);
}

// =========================================================================================
// modem_init — call from setup() after SD card is ready
// =========================================================================================
static void modem_read_config();  // forward declaration

void modem_init() {
#ifdef USE_SPEAKER
    speaker_selftest();    // beep check (plays on core 1 while the lamp test runs)
#endif
#ifdef USE_PANEL
    panel_init();          // lamp test
#endif
    // S-register defaults
    memset(s_reg, 0, sizeof(s_reg));
    s_reg[S_ESCAPE]    = '+';
    s_reg[S_CR]        = 13;
    s_reg[S_LF]        = 10;
    s_reg[S_BS]        = 8;
    s_reg[S_GUARDTIME] = 50;

    cmd_len     = 0;
    cmd_buf[0]  = 0;
    last_cmd[0] = 0;

    modem_read_config();

    // --- Connect to WiFi ---
    bool connected = false;
    if (modem_ssid[0] != 0) {
        _puts("WiFi SSID        [\e[1m");
        _puts(modem_ssid);
        _puts("\e[0m]\r\n");
        _puts("WiFi connecting  [");

        WiFi.begin(modem_ssid, modem_pass[0] ? modem_pass : NULL);
        uint32 start = millis();
        while (WiFi.status() != WL_CONNECTED) {
            if (millis() - start > 15000) break;
            delay(250);
            _putcon('.');
        }

        if (WiFi.status() == WL_CONNECTED) {
            connected = true;
            _puts(" \e[1mOK\e[0m ]\r\n");
            _puts("WiFi IP          [\e[1m");
            _puts(WiFi.localIP().toString().c_str());
            _puts("\e[0m]\r\n");
        } else {
            _puts(" \e[1mFAILED\e[0m ]\r\n");
        }
    } else {
        _puts("WiFi             [\e[1mno SSID — edit MODEM.CFG\e[0m]\r\n");
    }

    // --- Start listen server ---
    if (connected && modem_listen_port > 0) {
        modem_listen_restart();
        char portstr[8];
        snprintf(portstr, sizeof(portstr), "%u", modem_listen_port);
        _puts("Modem listen     [\e[1mTCP port ");
        _puts(portstr);
        _puts("\e[0m]\r\n");
    }

    modem_state = connected ? MODEM_COMMAND : MODEM_OFFLINE;
    {
        char d[40];
        uart_describe(d, sizeof(d));
        _puts("Virtual UART     [\e[1m"); _puts(d); _puts("\e[0m]\r\n");
    }
    _puts("Modem            [\e[1m");
    _puts(connected ? "COMMAND" : "OFFLINE");
    _puts("\e[0m]\r\n");
}

// =========================================================================================
// modem_update — call on every BIOS entry to keep the state machine alive
// =========================================================================================

// =========================================================================================
#ifdef USE_PANEL
// Refresh the front panel (self rate-limited to 50 Hz). Also called from the console
// wait loop so activity LEDs go out while CP/M sits at a prompt.
void modem_panel_tick() {
    static uint32 last = 0;
    uint32 now = millis();
    if ((now - last) < 20) return;
    last = now;
    bool cd = modem_dcd();
    panel_show(modem_state != MODEM_OFFLINE,      // MR
               s_reg[S_AUTOANSWER] > 0,           // AA
               cd,                                // CD
               cd,                                // OH (dialing handled in modem_dial)
               modem_state == MODEM_RINGING);
}
#endif

void modem_update() {
#ifdef USE_PANEL
    modem_panel_tick();
#endif

    uint32 now_ms = millis();

    // --- Rate-limit: cap WiFi polling at ~50 Hz (every 20 ms).
    //     modem_update() is called on every BIOS/BDOS entry; at Z80 emulation
    //     speed that is 100K+ calls/sec, which can stress the CYW43/lwIP stack.
    //     50 Hz is more than sufficient for interactive modem use. ---
    static uint32 last_update_ms = 0;
    if ((now_ms - last_update_ms) < 20) return;
    last_update_ms = now_ms;

    // --- Drain incoming TCP data into RX ring buffer ---
    // --- Held result code: deliver it once the sound has finished ---
#ifdef USE_SPEAKER
    if (held_rc && !speaker_playing()) modem_release_held();
#endif

    if (modem_state == MODEM_ONLINE && !held_rc) {
        while (uart_rts && modem_client.available() && !rx_full()) {   // RTS low: hold data in TCP
            telnet_rx((uint8)modem_client.read());
        }

        // --- +++ guard time: confirm escape after silence ---
        if (escape_count >= 3) {
            uint32 guard_ms = s_reg[S_GUARDTIME] * 20UL;
            if ((millis() - escape_last_ms) >= guard_ms) {
                modem_enter_command_mode();
                return;
            }
        }
    }

    // --- Detect TCP disconnect ---
    if (modem_state == MODEM_ONLINE) {
        bool disc = !modem_client.connected() && !modem_client.available();
        if (disc) {
            modem_hangup(true);  // sends NO CARRIER
            return;
        }
    }

    // --- Check for incoming connections (COMMAND mode only).
    //     Cooldown: wait at least 500 ms after leaving RINGING before accepting
    //     again — prevents rapid accept/drop cycles that exhaust lwIP PCBs. ---
    static uint32 last_accept_ms = 0;
    if (modem_state == MODEM_COMMAND && modem_server != NULL) {
        if ((now_ms - last_accept_ms) >= 500) {
            WiFiClient incoming = modem_server->accept();
            if (incoming) {
                if (s_reg[S_AUTOANSWER] > 0) {
                    // Auto-answer immediately
                    modem_client = incoming;
                    modem_client.setNoDelay(true);
                    modem_state       = MODEM_ONLINE;
                    online_last_tx_ms = millis();
                    escape_count      = 0;
                    telnet_reset();
#ifdef USE_SPEAKER
                    speaker_handshake();
#endif
                    modem_response_after_sound(RC_CONNECT);
                } else {
                    // Ring — wait for ATA
                    if (modem_pending.connected()) modem_pending.stop();
                    modem_pending        = incoming;
                    s_reg[S_RINGCOUNT]   = 0;
                    modem_state          = MODEM_RINGING;
                    dbg_puts("[DBG:RINGING start]\r\n");
#ifdef USE_SPEAKER
                    speaker_ring();
#endif
                    modem_response(RC_RING);
                }
            }
        }
    }

    // --- RINGING: send periodic RING, check for caller drop, handle auto-answer ---
    if (modem_state == MODEM_RINGING) {
        static uint32 last_ring_ms = 0;

        bool pconn = modem_pending.connected();

        if (!pconn) {
            // Caller gave up — explicitly close PCB, start cooldown, return to COMMAND
            dbg_puts("[DBG:RINGING->CMD caller dropped]\r\n");
            modem_pending.stop();           // release lwIP PCB explicitly
            modem_state        = MODEM_COMMAND;
            s_reg[S_RINGCOUNT] = 0;
            last_accept_ms     = now_ms;   // begin accept cooldown
        } else if ((millis() - last_ring_ms) > 4000) {
            last_ring_ms = millis();
            s_reg[S_RINGCOUNT]++;
            // Only push RING if rx_buf has plenty of space (don't flood if Z80 is slow)
            if (rx_count() < (MODEM_RX_BUFSIZE * 3 / 4)) {
                modem_response(RC_RING);
            }
#ifdef USE_SPEAKER
            speaker_ring();
#endif

            if (s_reg[S_AUTOANSWER] > 0 &&
                s_reg[S_RINGCOUNT] >= s_reg[S_AUTOANSWER]) {
                modem_client = modem_pending;
                modem_client.setNoDelay(true);
                modem_state       = MODEM_ONLINE;
                online_last_tx_ms = millis();
                escape_count      = 0;
                telnet_reset();
#ifdef USE_SPEAKER
                speaker_stop(); speaker_handshake();
#endif
                modem_response_after_sound(RC_CONNECT);
            }
        }
    }
}

// =========================================================================================
// modem_read_config — read MODEM.CFG from SD card root
// Format: KEY=VALUE  one per line, CRLF or LF terminated
// Keys:   SSID, PASS, LISTEN
// =========================================================================================
static void modem_read_config() {
    modem_ssid[0] = 0;
    modem_pass[0] = 0;

    File32 f;
    if (!f.open("MODEM.CFG", FILE_READ)) {
        _puts("MODEM.CFG        [\e[1mnot found\e[0m]\r\n");
        return;
    }

    char line[128];
    while (f.available()) {
        uint8 len = 0;
        while (f.available() && len < 127) {
            char c = (char)f.read();
            if (c == '\n') break;
            if (c != '\r') line[len++] = c;
        }
        line[len] = 0;
        if (len == 0) continue;

        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;

        char *key = line;
        char *val = eq + 1;

        if      (strcmp(key, "SSID")   == 0) strncpy(modem_ssid,        val, 63);
        else if (strcmp(key, "PASS")   == 0) strncpy(modem_pass,        val, 63);
        else if (strcmp(key, "UART") == 0) {
            if (!uart_config(val)) _puts("MODEM.CFG        [\e[1mbad UART= line, using 8250 @ 80\e[0m]\r\n");
        }
        else if (strcmp(key, "LISTEN") == 0) {
            long port = atol(val);
            if (port >= 0 && port <= 65535) modem_listen_port = (uint16)port;
        }
    }
    f.close();
    _puts("MODEM.CFG        [\e[1mloaded\e[0m]\r\n");
}

#endif // MODEM_H
