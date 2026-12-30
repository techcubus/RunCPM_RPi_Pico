#ifndef PRINTER_H
#define PRINTER_H

// =========================================================================================
// printer.h — LST: spooler: each print job becomes its own file on the SD card
//
// Every byte sent to the CP/M list device (BDOS fn 5 L_WRITE, BIOS B_LIST) goes to
//   <SPOOL_DRIVE>/0/JOBnnnn.PRN     e.g. P/0/JOB0001.PRN  →  P: user 0 in CP/M
//
// A job is closed (and flushed to the card) when:
//   - the program that was printing exits back to the CCP (spool_end), or
//   - nothing has been printed for SPOOL_IDLE_MS (spool_update).
// The next byte printed starts a new job with the next free number. Numbers continue
// from the highest JOBnnnn.PRN already in the directory, and wrap 9999 → 0001.
// =========================================================================================

#ifdef USE_SPOOL

#ifndef SPOOL_DRIVE
#define SPOOL_DRIVE   'P'
#endif
#ifndef SPOOL_IDLE_MS
#define SPOOL_IDLE_MS 5000
#endif

static File32 spool_f;
static bool   spool_open    = false;
static uint16 spool_next    = 0;     // 0 = not yet scanned
static uint32 spool_last_ms = 0;
static uint32 spool_bytes   = 0;
static char   spool_name[20];        // "P/0/JOB0001.PRN"

static const char spool_dir[] = { SPOOL_DRIVE, FOLDERCHAR, '0', 0 };

// Find the highest existing JOBnnnn.PRN and continue after it
static void spool_scan() {
    uint16 maxn = 0;
    File32 dir, e;
    if (dir.open(spool_dir)) {
        char n[16];
        while (e.openNext(&dir, O_RDONLY)) {
            e.getName(n, sizeof(n));
            e.close();
            if (strlen(n) == 11 && strncmp(n, "JOB", 3) == 0 && strcmp(n + 7, ".PRN") == 0) {
                uint16 v = 0;
                bool digits = true;
                for (uint8 i = 3; i < 7; i++) {
                    if (n[i] < '0' || n[i] > '9') { digits = false; break; }
                    v = v * 10 + (uint16)(n[i] - '0');
                }
                if (digits && v > maxn) maxn = v;
            }
        }
        dir.close();
    }
    spool_next = (maxn >= 9999) ? 1 : maxn + 1;
}

static void spool_begin() {
    const char drv[2] = { SPOOL_DRIVE, 0 };
    if (!SD.exists(drv))       SD.mkdir(drv);
    if (!SD.exists(spool_dir)) SD.mkdir(spool_dir);
    if (spool_next == 0) spool_scan();

    snprintf(spool_name, sizeof(spool_name), "%s%cJOB%04u.PRN",
             spool_dir, FOLDERCHAR, (unsigned)spool_next);
    spool_next = (spool_next >= 9999) ? 1 : spool_next + 1;

    spool_f     = SD.open(spool_name, O_CREAT | O_WRITE | O_TRUNC);
    spool_open  = true;            // even on failure, so we don't retry every byte
    spool_bytes = 0;
    dbg_puts("[LST] open ");  dbg_puts(spool_name);
    dbg_puts(spool_f ? "\r\n" : " FAILED\r\n");
}

// Close the current job, if any
void spool_end() {
    if (!spool_open) return;
    if (spool_f) spool_f.close();
    spool_open = false;
    dbg_puts("[LST] close "); dbg_puts(spool_name);
    dbg_puts(" ");            dbg_uint32(spool_bytes);
    dbg_puts(" bytes\r\n");
}

// One byte to the list device
void spool_putc(uint8 ch) {
    if (!spool_open) spool_begin();
    if (spool_f) { spool_f.write(ch); spool_bytes++; }
    spool_last_ms = millis();
}

// Cheap; call often (BIOS/BDOS entry, console wait loop) to close idle jobs
void spool_update() {
    if (spool_open && (millis() - spool_last_ms) >= SPOOL_IDLE_MS) spool_end();
}

#endif // USE_SPOOL
#endif // PRINTER_H
