; MODEM.COM — minimal CP/M modem terminal
; Bridges the CP/M console ↔ RunCPM virtual WiFi modem via BIOS AUX calls.
; Assemble: z80asm -i MODEM.ASM -o MODEM.COM   (or run make_modem_com.py)
;
; BIOS entry points used:
;   B_AUXOUT  BIOS+18  send byte to modem   (char in C register)
;   B_READER  BIOS+21  receive byte          (returns char in A)
;   B_AUXIST  BIOS+54  AUX input status      (returns 0xFF=ready, 0x00=empty)
;
; Full duplex: keys are read with BDOS fn 6 (no local echo) and sent to the modem.
; What you see comes back from the modem — its ATE1 echo in command mode, and the
; remote's echo when online (telnet servers, BBSes). Plain TCP peers that don't echo
; won't show your typing.
;
; Ctrl-] (1DH) exits to CP/M (the connection stays up). Ctrl-C is sent to the remote.
;
        ORG     0100H
BDOS:   EQU     0005H
EXITKEY: EQU    1DH             ; Ctrl-]

START:
        LD      HL,(0001H)      ; warm-boot vector = BIOS+3
        DEC     HL
        DEC     HL
        DEC     HL              ; HL = BIOS base
        LD      (BIOSBASE),HL
        LD      DE,BANNER
        LD      C,9             ; BDOS fn 9 — print banner
        CALL    BDOS

; ---- main loop ----
MAIN_LOP:
        CALL    AUXIST_F        ; A = FFH if modem byte waiting
        OR      A
        JR      Z,CHK_CON
        CALL    READER_F        ; A = byte from modem
        LD      E,A
        LD      C,2             ; BDOS fn 2 — console output
        CALL    BDOS
        JR      MAIN_LOP

CHK_CON:
        LD      C,6             ; BDOS fn 6 — direct console I/O
        LD      E,0FFH          ; E=FF: return key or 0, no echo
        CALL    BDOS
        OR      A
        JR      Z,MAIN_LOP      ; no key
        CP      EXITKEY
        RET     Z               ; Ctrl-] → back to CP/M
        CALL    AUXOUT_A        ; forward key to modem
        JR      MAIN_LOP

; ---- BIOS call stubs ----

; B_AUXIST — AUX input status (BIOS+54)
; Returns A = FFH (ready) or 00H (empty)
AUXIST_F:
        LD      HL,(BIOSBASE)
        LD      DE,54
        ADD     HL,DE
        JP      (HL)

; B_READER — AUX input char (BIOS+21)
; Returns char in A
READER_F:
        LD      HL,(BIOSBASE)
        LD      DE,21
        ADD     HL,DE
        JP      (HL)

; B_AUXOUT — AUX output (BIOS+18)
; Entry: A = char to send (BIOS reads char from C register)
; Clobbers HL, DE (and whatever the BIOS clobbers) — callers must save them.
AUXOUT_A:
        PUSH    AF
        LD      HL,(BIOSBASE)
        LD      DE,18
        ADD     HL,DE
        POP     AF
        LD      C,A
        JP      (HL)

; ---- data ----
BIOSBASE: DW    0000H           ; filled at startup
BANNER: DB      'MODEM ready - type AT commands, Ctrl-] exits',13,10,'$'

        END
