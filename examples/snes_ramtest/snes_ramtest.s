; snes_ramtest: a test ROM for snes2cpp (not a game, nothing to play).
; HiROM, FastROM, 128 KB, with the hard cases of code in RAM and HiROM:
;
;   - HiROM: the vectors land in bank $00 ($C0:8000's mirror) and jump to
;     code below $8000 in bank $C0; JSL to bank $C1 below $8000, and to the
;     same bytes through the slow mirror bank $41
;   - code copied to $7E:2000 with MVN that changes its own immediate
;     operand every time round its loop (so RAM holds four versions of it
;     in turn, and the change lands while it runs)
;   - two different routines copied in turn to $00:0300 (work RAM through
;     bank $00), called with JSL $000300
;   - code DMA'd to $7E:4000 through WMDATA ($2180), with a JSR inside RAM
;     and 16-bit code
;   - the main loop never waits, so the NMI lands in the middle of all of it
;
; The NMI shows the running sum as the backdrop colour, so every frame's
; picture depends on what the code in RAM did: snes2cpp's check is that the
; translated program gives the same picture as --interpret every frame.
;
; Build: ca65 snes_ramtest.s && ld65 -C hirom.cfg snes_ramtest.o -o snes_ramtest.sfc
;        python3 fixsum.py snes_ramtest.sfc

.p816
.smart +

sum     = $40           ; 16 bits
frames  = $42
version = $44           ; which routine is at $00:0300

RAM_A   = $7E2000
RAM_B   = $000300
RAM_C   = $7E4000

; ---- bank $C0 below $8000: the program (HiROM: all of the bank is ROM)
.segment "CODE"

Reset:
    rep #$30
    ldx #$1FFF
    txs
    lda #$0000
    tcd
    sta sum
    sta frames
    sta version
    sep #$20
    lda #$01
    sta $420D           ; FastROM
    lda #$80
    pha
    plb                 ; data bank $80: the I/O registers (bank $C0 is all ROM)
    lda #$80
    sta $2100           ; forced blank while setting up
    stz $2121
    stz $2122
    stz $2122
    stz $212C           ; nothing but the backdrop
    lda #$0F
    sta $2100

    ; routine A to $7E:2000
    rep #$30
    ldx #.loword(RoutineA)
    ldy #.loword(RAM_A)
    lda #RoutineA_end - RoutineA - 1
    phb
    mvn #^RoutineA, #^RAM_A
    plb                 ; (MVN leaves the data bank at $7E)
    ; routine C to $7E:4000 by DMA through WMDATA
    sep #$20
    lda #<.loword(RAM_C)
    sta $2181
    lda #>.loword(RAM_C)
    sta $2182
    lda #$00
    sta $2183           ; bank $7E
    stz $4300           ; one register, A to B
    lda #$80
    sta $4301           ; $2180
    rep #$20
    lda #.loword(RoutineC)
    sta $4302
    lda #RoutineC_end - RoutineC
    sta $4305
    sep #$20
    lda #^RoutineC
    sta $4304
    lda #$01
    sta $420B
    jsr CopyB
    lda #$80
    sta $4200           ; NMI on
    cli

Main:
    rep #$10
    sep #$20
    jsl RAM_A           ; adds up, changing itself
    jsl RAM_B           ; one of two routines
    jsl RAM_C           ; DMA'd, 16-bit, a JSR inside RAM
    jsl FarHigh         ; bank $C1 below $8000
    jsl FarMirror       ; the same, through bank $41
    ; every 32 frames: the other routine to $00:0300
    lda frames
    and #$1F
    bne Main
    lda frames
    cmp version
    beq Main
    sta version
    jsr CopyB
    bra Main

; copies RoutineB1 or RoutineB2 (by bit 5 of the frame count) to $00:0300,
; one byte at a time from translated ROM code
CopyB:
    php
    rep #$10
    sep #$20
    ldx #$0000
    lda frames
    and #$20
    bne @two
@one:
    lda f:RoutineB1,x
    sta f:RAM_B,x
    inx
    cpx #RoutineB1_end - RoutineB1
    bne @one
    plp
    rts
@two:
    lda f:RoutineB2,x
    sta f:RAM_B,x
    inx
    cpx #RoutineB2_end - RoutineB2
    bne @two
    plp
    rts

Nmi:
    rep #$30
    pha
    phx
    sep #$20
    lda $4210           ; acknowledge
    inc frames
    stz $2121
    rep #$20
    lda sum
    and #$7FFF
    sep #$20
    sta $2122
    xba
    sta $2122
    rep #$30
    plx
    pla
    rti

; ---- copied to RAM (assembled for their RAM addresses)
RoutineA:
.org .loword(RAM_A)
.a8
.i16
    ldx #$0040
RA_loop:
    lda #$01            ; the operand is changed below: 1, 2, 3, 4, 1, ...
RA_imm = * - 1
    rep #$21
    and #$00FF
    adc sum
    sta sum
    sep #$20
    lda f:$7E0000 + RA_imm
    and #$03
    inc a
    sta f:$7E0000 + RA_imm
    dex
    bne RA_loop
    rtl
.reloc
RoutineA_end:

RoutineB1:
.org .loword(RAM_B)
    rep #$20
    lda sum
    eor #$1357
    sta sum
    sep #$20
    rtl
.reloc
RoutineB1_end:

RoutineB2:
.org .loword(RAM_B)
    rep #$20
    lda sum
    clc
    adc #$0101
    asl a
    sta sum
    sep #$20
    nop
    rtl
.reloc
RoutineB2_end:

RoutineC:
.org .loword(RAM_C)
    php
    rep #$30
    ldy #$0003
@again:
    jsr Twice           ; inside RAM, bank $7E
    dey
    bpl @again
    plp
    rtl
Twice:
    lda sum
    xba
    eor #$00FF
    sta sum
    rts
.reloc
RoutineC_end:

; ---- bank $C0 from $8000 (bank $00 sees it too): the vectors' stubs
.segment "STUBS"
ResetStub:
    sei
    clc
    xce
    jml Reset
NmiStub:
    jml Nmi
EmptyHandler:
    rti

.segment "HEADER"
    .byte "SNES2CPP RAMTEST     "           ; 21 bytes
    .byte $31                           ; HiROM, FastROM
    .byte $00                           ; ROM only
    .byte $07                           ; 128 KB
    .byte $00                           ; no SRAM
    .byte $01                           ; North America
    .byte $00                           ; licensee
    .byte $00                           ; version
    .word $FFFF, $0000                  ; checksum complement, checksum (fixsum.py)

.segment "VECTORS"
    .word 0, 0
    .word .loword(EmptyHandler)         ; COP
    .word .loword(EmptyHandler)         ; BRK
    .word .loword(EmptyHandler)         ; ABORT
    .word .loword(NmiStub)              ; NMI
    .word 0
    .word .loword(EmptyHandler)         ; IRQ
    .word 0, 0
    .word .loword(EmptyHandler)         ; COP
    .word 0
    .word .loword(EmptyHandler)         ; ABORT
    .word .loword(EmptyHandler)         ; NMI
    .word .loword(ResetStub)            ; RESET
    .word .loword(EmptyHandler)         ; IRQ / BRK

; ---- bank $C1, below $8000
.segment "BANK1"
FarHigh:
    php
    rep #$20
    lda sum
    clc
    adc f:Constant      ; data in bank $C1
    sta sum
    plp
    rtl
FarMirror = FarHigh - $C10000 + $410000     ; the same bytes through the slow bank $41
Constant:
    .word $0203
