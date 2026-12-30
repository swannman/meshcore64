;
; NMI-driven ACIA receive for SwiftLink at $DE00
;
; Hooks the C64 NMI vector ($0318) to check the ACIA on every
; non-maskable interrupt.  When data is available, stores it in
; a 256-byte ring buffer before returning via RTI.
;
; The ACIA generates NMI when RDRF is set (with VICE -acia1irq 1).
; NMI is edge-triggered on the 6502: each new byte arrival
; triggers exactly one NMI.  Reading ACIA_DATA clears RDRF and
; re-arms the NMI for the next byte.
;
; If the NMI was not caused by the ACIA (e.g. RESTORE key),
; we chain to the old NMI handler.
;

        .export _nmi_rx_init
        .export _nmi_rx_buf
        .export _nmi_rx_head
        .export _nmi_rx_tail
        .export _nmi_rx_overflow

        .segment "BSS"

_nmi_rx_buf:      .res 256      ; Ring buffer (256 bytes, wraps naturally)
_nmi_rx_head:     .res 1        ; Write position (updated by NMI handler)
_nmi_rx_tail:     .res 1        ; Read position (updated by main code)
_nmi_rx_overflow: .res 1        ; Set to 1 when a byte was dropped (buffer full)
old_nmi:          .res 2        ; Saved old NMI vector (lo, hi)
hooked:           .res 1        ; Non-zero once our handler is installed

        .segment "CODE"

; ACIA registers
ACIA_DATA   = $DE00
ACIA_STATUS = $DE01
ACIA_CMD    = $DE02
ACIA_RDRF   = $08              ; Receive Data Register Full bit

; NMI vector in C64 RAM (NMINV)
NMINV       = $0318

;---------------------------------------------------------------
; void nmi_rx_init(void)
;
; Reset the ring buffer, install our NMI handler (first call only)
; and enable ACIA RX interrupts.  Safe to call on every reconnect.
;---------------------------------------------------------------
_nmi_rx_init:
        ; Clear ring buffer state
        lda     #0
        sta     _nmi_rx_head
        sta     _nmi_rx_tail
        sta     _nmi_rx_overflow

        ; Drain any pending ACIA byte
        lda     ACIA_STATUS
        and     #ACIA_RDRF
        beq     @no_drain
        lda     ACIA_DATA       ; Discard
@no_drain:

        ; Install the handler exactly once.  Saving the vector again on a
        ; later call would make old_nmi point at our own handler, and a
        ; non-ACIA NMI (RESTORE key) would then chain to itself forever.
        lda     hooked
        bne     @installed

        sei
        lda     NMINV
        sta     old_nmi
        lda     NMINV+1
        sta     old_nmi+1

        lda     #<nmi_handler
        sta     NMINV
        lda     #>nmi_handler
        sta     NMINV+1
        cli

        lda     #1
        sta     hooked
@installed:

        ; Enable ACIA RX interrupt:
        ; Command register: DTR active, RX IRQ enabled (bit1=0), TX no IRQ + RTS low
        ; Value $09 = 0000_1001: DTR on, RX int enabled, TX bits=10 (no IRQ, RTS low)
        lda     #$09
        sta     ACIA_CMD
        rts

;---------------------------------------------------------------
; Store the byte in A into the ring buffer.  If the buffer is full
; the byte is dropped and the overflow flag is set, rather than
; silently wrapping over 256 unread bytes.
;---------------------------------------------------------------
.macro  store_byte
        .local  @full, @stored
        ldx     _nmi_rx_head
        inx                     ; Wraps at 256 (8-bit X)
        cpx     _nmi_rx_tail
        beq     @full
        dex
        sta     _nmi_rx_buf,x
        inx
        stx     _nmi_rx_head
        jmp     @stored
@full:
        lda     #1
        sta     _nmi_rx_overflow
@stored:
.endmacro

;---------------------------------------------------------------
; NMI handler
;
; The KERNAL NMI entry at $FE43 does: SEI, JMP ($0318)
; Registers are NOT saved yet when we get control.
; We must save/restore A, X, Y ourselves.
;
; If ACIA has data (RDRF set), buffer it and RTI.
; If not (RESTORE key or other source), chain to old handler.
;---------------------------------------------------------------
nmi_handler:
        ; Save registers
        pha
        txa
        pha
        tya
        pha

        ; Check if ACIA has data
        lda     ACIA_STATUS
        and     #ACIA_RDRF
        beq     @not_acia

        ; ACIA has a byte — buffer it
        lda     ACIA_DATA       ; Read byte (clears RDRF, re-arms NMI)
        store_byte

        ; Check again — might have another byte (burst mode)
        lda     ACIA_STATUS
        and     #ACIA_RDRF
        beq     @done
        lda     ACIA_DATA
        store_byte

@done:
        ; Restore registers and return from NMI
        pla
        tay
        pla
        tax
        pla
        rti

@not_acia:
        ; Not our interrupt (RESTORE key etc.) — chain to old handler
        ; Restore our saved registers first, then let old handler
        ; save its own and process
        pla
        tay
        pla
        tax
        pla
        jmp     (old_nmi)
