#ifndef UART_H
#define UART_H

// =========================================================================================
// uart.h — emulated serial chips in front of the WiFi modem
//
// CP/M programs that drive a serial chip directly (IN/OUT) see one of these chips at the
// configured ports; bytes go to/from the same modem engine as the BIOS AUX path.
//
//   MODEM.CFG   UART=<chip>[,<port1>[,<port2>]]     ports in hex
//   AT command  AT+U=<chip>[,<port1>[,<port2>]]     AT+U? shows the current setting
//
//   chip   port1 (default)           port2 (default)        notes
//   8250   base (80): +0 RBR/THR +1 IER +2 IIR/FCR +3 LCR +4 MCR +5 LSR +6 MSR +7 SCR
//   6850   control/status (80)       data (port1+1)         Motorola ACIA, e.g. 88-2SIO
//   8251   data (80)                 control/status (+1)    Intel USART
//   SIO    data (80)                 control (port1+2)      Z80 SIO/DART, one channel
//   OFF    no ports (BIOS AUX only)
//
// Modem signals, all chips:  DCD = TCP connected   CTS = modem can take a byte
//                            DSR = modem ready     RI  = incoming call ringing
// Program-driven signals:    RTS low  → modem stops passing received data (flow control)
//                            DTR drop → hang up, if AT&D2
// =========================================================================================

#ifdef USE_MODEM

// ---- provided by modem.h ----
bool  modem_rx_available();
uint8 modem_read();
void  modem_write(uint8 ch);
bool  modem_tx_ready();
bool  modem_dcd();
bool  modem_dsr();
bool  modem_ri();
void  modem_dtr_drop();
void  modem_update();

enum { UART_OFF = 0, UART_8250, UART_6850, UART_8251, UART_SIO };
static const char *const uart_names[] = { "OFF", "8250", "6850", "8251", "SIO" };

static uint8 uart_chip  = UART_8250;
static uint8 uart_p1    = UART_BASE;
static uint8 uart_p2    = 0;
static bool  uart_rts   = true;     // read by modem.h: false = hold received data
static bool  uart_dtr   = true;

static void uart_set_dtr(bool on) {
    if (uart_dtr && !on) modem_dtr_drop();
    uart_dtr = on;
}

// ---------------------------------------------------------------- 8250 / 16550 state
static uint8 u50_ier, u50_fcr, u50_lcr = 0x03, u50_mcr = 0x03, u50_scr, u50_dll = 0x0C, u50_dlm;
static uint8 u50_msr_last;          // signal bits (7:4) as of the last MSR read

// ---------------------------------------------------------------- 6850 state
static uint8 u68_ctrl = 0x15;       // 8N1, /16, RTS low (asserted), no interrupts

// ---------------------------------------------------------------- 8251 state
enum { U51_MODE, U51_SYNC1, U51_SYNC2, U51_CMD };
static uint8 u51_state = U51_CMD;   // start as if the BIOS already initialised it
static uint8 u51_mode  = 0x4E;      // async 8N1 x16
static uint8 u51_cmd   = 0x37;      // TxEN, DTR, RxE, error reset, RTS

// ---------------------------------------------------------------- Z80 SIO state
static uint8 usio_ptr;
static uint8 usio_wr[8];

static void uart_reset_state() {
    uart_rts = true; uart_dtr = true;
    u50_ier = 0; u50_fcr = 0; u50_lcr = 0x03; u50_mcr = 0x03; u50_scr = 0; u50_dll = 0x0C; u50_dlm = 0;
    u50_msr_last = 0;
    u68_ctrl = 0x15;
    u51_state = U51_CMD; u51_mode = 0x4E; u51_cmd = 0x37;
    usio_ptr = 0;
    memset(usio_wr, 0, sizeof(usio_wr));
    usio_wr[3] = 0xC1;              // Rx 8 bits, Rx enable
    usio_wr[4] = 0x44;              // x16, 1 stop
    usio_wr[5] = 0xEA;              // DTR, Tx 8 bits, Tx enable, RTS
}

static uint8 uart_hex(const char *&p, bool &ok) {
    while (*p == ' ') p++;
    uint16 v = 0; uint8 n = 0;
    for (;; p++, n++) {
        char c = *p;
        if      (c >= '0' && c <= '9') v = (uint16)(v * 16 + (c - '0'));
        else if (c >= 'A' && c <= 'F') v = (uint16)(v * 16 + (c - 'A' + 10));
        else if (c >= 'a' && c <= 'f') v = (uint16)(v * 16 + (c - 'a' + 10));
        else break;
    }
    if (n == 0 || n > 2) ok = false;
    return (uint8)v;
}

// Parse "chip[,p1[,p2]]". Returns false (and changes nothing) on a bad string.
bool uart_config(const char *s) {
    while (*s == ' ') s++;
    uint8 chip = 0xFF;
    for (uint8 i = 0; i < 5; i++) {
        size_t n = strlen(uart_names[i]);
        if (strncasecmp(s, uart_names[i], n) == 0 && (s[n] == 0 || s[n] == ',' || s[n] == ' ')) {
            chip = i; s += n; break;
        }
    }
    if (chip == 0xFF) return false;

    bool ok = true;
    uint8 p1 = UART_BASE, p2;
    bool have2 = false;
    while (*s == ' ') s++;
    if (*s == ',') { s++; p1 = uart_hex(s, ok); }
    while (*s == ' ') s++;
    if (*s == ',') { s++; p2 = uart_hex(s, ok); have2 = true; }
    while (*s == ' ') s++;
    if (!ok || *s) return false;

    if (!have2) {
        switch (chip) {
        case UART_6850: case UART_8251: p2 = p1 + 1; break;
        case UART_SIO:                  p2 = p1 + 2; break;
        default:                        p2 = 0;      break;
        }
    }
    if (chip == UART_8250 && p1 > 0xF8) return false;          // needs 8 ports
    if ((chip == UART_6850 || chip == UART_8251 || chip == UART_SIO) && p1 == p2) return false;

    uart_chip = chip; uart_p1 = p1; uart_p2 = p2;
    uart_reset_state();
    return true;
}

// "8250 @ 0x80-0x87" etc. into buf
void uart_describe(char *buf, size_t n) {
    switch (uart_chip) {
    case UART_OFF:  snprintf(buf, n, "OFF"); break;
    case UART_8250: snprintf(buf, n, "8250 @ 0x%02X-0x%02X", uart_p1, uart_p1 + 7); break;
    case UART_6850: snprintf(buf, n, "6850 ctrl 0x%02X data 0x%02X", uart_p1, uart_p2); break;
    case UART_8251: snprintf(buf, n, "8251 data 0x%02X ctrl 0x%02X", uart_p1, uart_p2); break;
    case UART_SIO:  snprintf(buf, n, "SIO data 0x%02X ctrl 0x%02X", uart_p1, uart_p2); break;
    }
}

static inline uint8 uart_rx() { return modem_rx_available() ? modem_read() : 0; }

// ========================================================================================= 8250
static uint8 u50_in(uint8 r) {
    bool dlab = u50_lcr & 0x80;
    switch (r) {
    case 0: return dlab ? u50_dll : uart_rx();
    case 1: return dlab ? u50_dlm : u50_ier;
    case 2: return (u50_fcr & 0x01) ? 0xC1 : 0x01;            // no interrupt pending
    case 3: return u50_lcr;
    case 4: return u50_mcr;
    case 5: {
        modem_update();                                      // keep the modem alive for pollers
        uint8 lsr = 0;
        if (modem_rx_available()) lsr |= 0x01;               // DR
        if (modem_tx_ready())     lsr |= 0x60;               // THRE, TEMT
        return lsr;
    }
    case 6: {
        modem_update();
        uint8 sig = 0;
        if (modem_tx_ready()) sig |= 0x10;                   // CTS
        if (modem_dsr())      sig |= 0x20;                   // DSR
        if (modem_ri())       sig |= 0x40;                   // RI
        if (modem_dcd())      sig |= 0x80;                   // DCD
        if (u50_mcr & 0x10) {                                // loopback: RTS→CTS DTR→DSR OUT1→RI OUT2→DCD
            sig = (uint8)(((u50_mcr & 0x02) << 3) | ((u50_mcr & 0x01) << 5) |
                          ((u50_mcr & 0x04) << 4) | ((u50_mcr & 0x08) << 4));
        }
        uint8 chg = sig ^ u50_msr_last;
        uint8 delta = (uint8)(((chg & 0x10) ? 0x01 : 0) | ((chg & 0x20) ? 0x02 : 0) |
                              (((chg & 0x40) && !(sig & 0x40)) ? 0x04 : 0) |   // TERI: RI fell
                              ((chg & 0x80) ? 0x08 : 0));
        u50_msr_last = sig;
        return sig | delta;
    }
    case 7: return u50_scr;
    }
    return 0xFF;
}

static void u50_out(uint8 r, uint8 v) {
    bool dlab = u50_lcr & 0x80;
    switch (r) {
    case 0: if (dlab) u50_dll = v; else modem_write(v); break;
    case 1: if (dlab) u50_dlm = v; else u50_ier = v & 0x0F; break;
    case 2: u50_fcr = v & 0xC9; break;
    case 3: u50_lcr = v; break;
    case 4:
        u50_mcr = v & 0x1F;
        uart_rts = v & 0x02;
        uart_set_dtr(v & 0x01);
        break;
    case 7: u50_scr = v; break;
    }
}

// ========================================================================================= 6850
//  status: b0 RDRF  b1 TDRE  b2 /DCD (1 = no carrier)  b3 /CTS  b7 IRQ (never)
//  control: b1:0 = 11 master reset; b6:5 = 10 → RTS high (not ready)
static uint8 u68_status() {
    modem_update();
    uint8 st = 0;
    if (modem_rx_available()) st |= 0x01;
    if (modem_tx_ready())     st |= 0x02;
    if (!modem_dcd())         st |= 0x04;
    return st;
}
static void u68_control(uint8 v) {
    u68_ctrl = v;
    if ((v & 0x03) == 0x03) return;                          // master reset: no line change
    uart_rts = ((v & 0x60) != 0x40);
}

// ========================================================================================= 8251
//  status: b0 TxRDY  b1 RxRDY  b2 TxEMPTY  b7 DSR (here = carrier: the 8251 has no DCD pin,
//          and 8251 modem setups usually wire carrier to DSR)
//  command: b0 TxEN b1 DTR b2 RxE b4 ER b5 RTS b6 IR (internal reset → expect mode byte)
static uint8 u51_status() {
    modem_update();
    uint8 st = 0;
    bool tx = modem_tx_ready();
    if (tx)                   st |= 0x05;                    // TxRDY, TxEMPTY
    if (modem_rx_available()) st |= 0x02;
    if (modem_dcd())          st |= 0x80;
    return st;
}
static void u51_control(uint8 v) {
    switch (u51_state) {
    case U51_MODE:
        u51_mode  = v;
        u51_state = (v & 0x03) ? U51_CMD : U51_SYNC1;        // sync mode: sync char(s) follow
        break;
    case U51_SYNC1:
        u51_state = (u51_mode & 0x80) ? U51_CMD : U51_SYNC2; // b7 = single sync char
        break;
    case U51_SYNC2:
        u51_state = U51_CMD;
        break;
    case U51_CMD:
        if (v & 0x40) { u51_state = U51_MODE; break; }       // internal reset
        u51_cmd  = v;
        uart_rts = v & 0x20;
        uart_set_dtr(v & 0x02);
        break;
    }
}

// ========================================================================================= Z80 SIO
//  control writes go to WR[ptr]; WR0 b2:0 selects the next register, b5:3 = 3 channel reset.
//  control reads return RR[ptr]: RR0 b0 Rx avail b2 Tx empty b3 DCD b5 CTS; RR1 b0 all sent
static uint8 usio_control_in() {
    uint8 r = usio_ptr; usio_ptr = 0;
    switch (r) {
    case 0: {
        modem_update();
        uint8 rr = 0;
        if (modem_rx_available()) rr |= 0x01;
        if (modem_tx_ready())     rr |= 0x04;
        if (modem_dcd())          rr |= 0x08;
        if (modem_tx_ready())     rr |= 0x20;
        return rr;
    }
    case 1: return 0x01;                                     // all sent
    case 2: return usio_wr[2];                               // vector (channel B on real chips)
    }
    return 0;
}
static void usio_control_out(uint8 v) {
    uint8 r = usio_ptr; usio_ptr = 0;
    if (r == 0) {
        usio_ptr = v & 0x07;
        if (((v >> 3) & 0x07) == 3) {                        // channel reset
            uint8 keep = usio_ptr;
            uart_reset_state();
            usio_ptr = keep;
        }
        return;
    }
    usio_wr[r] = v;
    if (r == 5) {
        uart_rts = v & 0x02;
        uart_set_dtr(v & 0x80);
    }
}

// ========================================================================================= ports
// Return true if the port belongs to the emulated chip (value in *v)
bool uart_in(uint8 port, uint8 *v) {
    switch (uart_chip) {
    case UART_8250:
        if ((uint8)(port - uart_p1) < 8) { *v = u50_in((uint8)(port - uart_p1)); return true; }
        break;
    case UART_6850:
        if (port == uart_p1) { *v = u68_status(); return true; }
        if (port == uart_p2) { *v = uart_rx();    return true; }
        break;
    case UART_8251:
        if (port == uart_p1) { *v = uart_rx();     return true; }
        if (port == uart_p2) { *v = u51_status();  return true; }
        break;
    case UART_SIO:
        if (port == uart_p1) { *v = uart_rx();          return true; }
        if (port == uart_p2) { *v = usio_control_in();  return true; }
        break;
    }
    return false;
}

bool uart_out(uint8 port, uint8 v) {
    switch (uart_chip) {
    case UART_8250:
        if ((uint8)(port - uart_p1) < 8) { u50_out((uint8)(port - uart_p1), v); return true; }
        break;
    case UART_6850:
        if (port == uart_p1) { u68_control(v);  return true; }
        if (port == uart_p2) { modem_write(v);  return true; }
        break;
    case UART_8251:
        if (port == uart_p1) { modem_write(v);  return true; }
        if (port == uart_p2) { u51_control(v);  return true; }
        break;
    case UART_SIO:
        if (port == uart_p1) { modem_write(v);       return true; }
        if (port == uart_p2) { usio_control_out(v);  return true; }
        break;
    }
    return false;
}

#endif // USE_MODEM
#endif // UART_H
