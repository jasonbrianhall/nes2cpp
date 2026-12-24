; snes_hello: a small original SNES demo for snes2cpp (nes2cpp's SNES path).
; Not a game: it uses the things a static recompiler has to get right.
;
;   - starts in emulation mode, goes native (clc / xce) and jumps to the
;     FastROM bank $80 with JML
;   - 8- and 16-bit code mixed with REP/SEP, PHP/PLP around subroutines
;   - JSL/RTL into bank $81, a JSR (abs,X) jump table, a "jump engine"
;     that reads the pointers after its JSR (as Super Mario World's
;     ExecutePtr does), a JMP through a pointer in RAM (which the converter
;     can't follow: it runs interpreted until a code record has it), and a
;     routine copied to RAM with MVN
;   - NMI (sprite DMA, scroll), a V-IRQ halfway down the screen (a second
;     scroll value), HDMA (a colour gradient), joypad auto-read, and a
;     sound program uploaded to the SPC700 through its IPL ROM
;
; Controls: Start begins, the D-pad moves the square, A beeps, L/R scroll
; (the lower half the other way), Select goes back.
;
; Build: ca65 snes_hello.s && ld65 -C lorom.cfg snes_hello.o -o snes_hello.sfc
;        python3 fixsum.py snes_hello.sfc

.p816
.smart +

; ---- direct page variables
nmi_count   = $00
last_count  = $01
pad         = $02       ; 16 bits, $4218
pad_new     = $04       ; pressed since last frame
state       = $06       ; 16 bits: 0 title, 2 playing (an index into StateTable)
spr_x       = $08
spr_y       = $0A
scroll_up   = $0C       ; 16 bits
scroll_down = $0E
jump_vec    = $10       ; 16 bits: where JMP (jump_vec) goes
beeps       = $12
dx          = $14
dy          = $16
pad_prev    = $18
ram_counter = $20       ; incremented by the routine in RAM
ptr         = $1A       ; 16 bits: ExecutePtr's pointer
colour      = $1C       ; 16 bits: the square's colour, set in NMI
oam         = $0200     ; 544 bytes, sent to OAM every NMI
RAM_CODE    = $7E1000

.segment "CODE"

; ---- vectors land in bank $00 (the same ROM as $80): go to $80 and native
ResetStub:
    sei
    clc
    xce                 ; native mode (M and X stay 8-bit)
    jml Reset
NmiStub:
    jml Nmi
IrqStub:
    jml Irq
EmptyHandler:
    rti

Reset:
    rep #$30
    ldx #$1FFF
    txs
    lda #$0000
    tcd
    sep #$20
    lda #$01
    sta $420D           ; FastROM
    phk
    plb                 ; data bank $80
    jsr ClearRegisters
    jsl InitVideo       ; in bank $81
    jsr CopyRamRoutine
    jsr InitSound
    rep #$30
    lda #$0000
    sta state
    sta scroll_up
    sta scroll_down
    sta ram_counter
    lda #.loword(AfterJump)
    sta jump_vec
    lda #120
    sta spr_x
    lda #100
    sta spr_y
    lda #$0001
    sta dx
    sta dy
    sep #$20
    stz beeps
    stz nmi_count
    stz last_count
    lda #112
    sta $4209           ; V-IRQ on line 112
    stz $420A
    lda #$80
    sta $420C           ; HDMA channel 7
    lda #$0F
    sta $2100           ; screen on
    lda #$A1
    sta $4200           ; NMI, V-IRQ, joypad auto-read
    cli

MainLoop:
    wai
    lda nmi_count
    cmp last_count
    beq MainLoop
    sta last_count
    jsr ReadPad
    rep #$10
    ldx state
    jsr (.loword(StateTable),x)
    sep #$30
    jsl RAM_CODE        ; runs from RAM: always interpreted
    jmp (.loword(jump_vec))  ; a computed jump: interpreted until a code record has it
AfterJump:
    jsr Blink
    jsr UpdateOam
    bra MainLoop

; ---- the square's colour every 16 frames, through the jump engine
Blink:
    lda nmi_count
    lsr a
    lsr a
    lsr a
    lsr a
    and #$01
    jsr ExecutePtr      ; jumps to the A'th pointer below; their RTS returns from Blink
    .addr .loword(BlinkRed), .loword(BlinkYellow)

BlinkRed:
    lda #$1F
    ldx #$00
    bra SetSquareColour
BlinkYellow:
    lda #$FF
    ldx #$03
SetSquareColour:
    sta colour
    stx colour + 1
    rts

; A = index: jump to that pointer in the table after the JSR that called
; this. The JSR's return address is taken off the stack, so the routine
; jumped to returns to whoever called the JSR's routine.
ExecutePtr:
    rep #$30
    and #$00FF
    asl a
    tay
    pla                 ; the JSR's last byte: the table is right after it
    sta ptr
    iny
    lda (ptr),y
    sta ptr
    sep #$30
    jmp (.loword(ptr))

StateTable:
    .addr .loword(StateTitle), .loword(StatePlay)

; ---- title: the square bounces by itself; Start begins
StateTitle:
    php
    rep #$20
    lda spr_x
    clc
    adc dx
    sta spr_x
    cmp #240
    bcc @x_ok
    lda dx
    eor #$FFFF
    inc a
    sta dx
@x_ok:
    lda spr_y
    clc
    adc dy
    sta spr_y
    cmp #200
    bcc @y_ok
    lda dy
    eor #$FFFF
    inc a
    sta dy
@y_ok:
    lda pad_new
    and #$1000          ; Start
    beq @done
    lda #2
    sta state
    jsr Beep
@done:
    plp
    rts

; ---- playing: the D-pad moves the square, A beeps, L/R scroll, Select ends
StatePlay:
    php
    rep #$20
    lda pad
    bit #$0800          ; up
    beq :+
    dec spr_y
:   bit #$0400          ; down
    beq :+
    inc spr_y
:   bit #$0200          ; left
    beq :+
    dec spr_x
:   bit #$0100          ; right
    beq :+
    inc spr_x
:   bit #$0020          ; L
    beq :+
    inc scroll_up
    dec scroll_down
:   bit #$0010          ; R
    beq :+
    dec scroll_up
    inc scroll_down
:   lda pad_new
    bit #$0080          ; A
    beq :+
    jsr Beep
:   lda pad_new
    bit #$2000          ; Select
    beq :+
    stz state
:   plp
    rts

; ---- the pad (auto-read), and what was pressed since the last frame
ReadPad:
    php
    rep #$20
:   lda $4212 - 1       ; wait for the auto-read (bit 0 of $4212)
    and #$0100
    bne :-
    lda $4218
    sta pad
    eor pad_prev
    and pad
    sta pad_new
    lda pad
    sta pad_prev
    plp
    rts

; ---- tell the SPC700 program to key the voice on
Beep:
    php
    sep #$20
    inc beeps
    lda beeps
    sta $2140
    plp
    rts

; ---- sprite 0 from spr_x / spr_y; the others off screen
UpdateOam:
    php
    sep #$20
    rep #$10
    lda spr_x
    sta oam
    lda spr_y
    sta oam + 1
    stz oam + 2
    lda #$30
    sta oam + 3
    ldx #4
    lda #$F0
:   sta oam + 1,x       ; y = 240: hidden
    inx
    inx
    inx
    inx
    cpx #512
    bne :-
    ldx #0
:   stz oam + 512,x     ; high table: small, x < 256
    inx
    cpx #32
    bne :-
    plp
    rts

ClearRegisters:
    sep #$30
    lda #$80
    sta $2100           ; forced blank
    ldx #$01
:   stz $2100,x         ; $2101-$210C
    inx
    cpx #$0D
    bne :-
:   stz $2100,x         ; $210D-$2114 twice (write-twice registers)
    stz $2100,x
    inx
    cpx #$15
    bne :-
    ldx #$23
:   stz $2100,x         ; window and colour math: $2123-$2133
    inx
    cpx #$34
    bne :-
    stz $4200
    rts

; ---- copy RamRoutine to $7E:1000 with MVN
CopyRamRoutine:
    php
    rep #$30
    lda #RamRoutineEnd - RamRoutine - 1
    ldx #.loword(RamRoutine)
    ldy #.loword(RAM_CODE)
    phb
    mvn #^RamRoutine, #^RAM_CODE    ; (source bank, destination bank)
    plb
    plp
    rts

; (copied to RAM and run there)
RamRoutine:
    php
    rep #$20
    lda ram_counter
    inc a
    sta ram_counter
    plp
    rtl
RamRoutineEnd:

; ---- the sound program through the IPL ROM ($2140-$2143)
InitSound:
    php
    sep #$20
    rep #$10
    ; wait for $BBAA
:   lda $2140
    cmp #$AA
    bne :-
:   lda $2141
    cmp #$BB
    bne :-
    lda #<SPC_START
    sta $2142
    lda #>SPC_START
    sta $2143
    lda #$01
    sta $2141           ; a transfer follows
    lda #$CC
    sta $2140
:   cmp $2140
    bne :-
    ldx #0
@byte:
    lda SpcCode,x
    sta $2141
    txa
    sta $2140
:   cmp $2140
    bne :-
    inx
    cpx #SpcCodeEnd - SpcCode
    bne @byte
    ; run it: the start address, then a jump (port 1 = 0)
    lda #<SPC_START
    sta $2142
    lda #>SPC_START
    sta $2143
    stz $2141
    txa
    clc
    adc #2
    sta $2140
:   cmp $2140
    bne :-
    plp
    rts

; ---- NMI: sprites by DMA, scroll for the top half
Nmi:
    rep #$30
    pha
    phx
    phy
    phb
    phd
    lda #$0000
    tcd
    sep #$20
    phk
    plb
    lda $4210           ; acknowledge
    ; OAM: DMA channel 0, $0200-$041F to $2104
    stz $2102
    stz $2103
    lda #$00
    sta $4300           ; one register, A to B
    lda #$04
    sta $4301
    rep #$20
    lda #oam
    sta $4302
    lda #544
    sta $4305
    sep #$20
    stz $4304
    lda #$01
    sta $420B
    lda scroll_up
    sta $210D
    lda scroll_up + 1
    sta $210D
    lda #$81
    sta $2121           ; sprite palette 0, colour 1
    lda colour
    sta $2122
    lda colour + 1
    sta $2122
    inc nmi_count
    rep #$30
    pld
    plb
    ply
    plx
    pla
    rti

; ---- V-IRQ on line 112: the lower half gets its own scroll
Irq:
    rep #$30
    pha
    sep #$20
    lda $4211           ; acknowledge
    lda scroll_down
    sta $210D
    lda scroll_down + 1
    sta $210D
    rep #$30
    pla
    rti

.segment "RODATA"

; SPC700 program (hand assembled), loaded at $0200 with its sample
; directory at $0300 and a looping square-wave BRR sample at $0310
SPC_START = $0200
SpcCode:
    .byte $8F,$6C,$F2, $8F,$20,$F3      ; FLG: unmuted, echo writes off
    .byte $8F,$0C,$F2, $8F,$50,$F3      ; main volume L
    .byte $8F,$1C,$F2, $8F,$50,$F3      ; main volume R
    .byte $8F,$00,$F2, $8F,$40,$F3      ; voice 0 volume L
    .byte $8F,$01,$F2, $8F,$40,$F3      ; voice 0 volume R
    .byte $8F,$02,$F2, $8F,$00,$F3      ; pitch low
    .byte $8F,$03,$F2, $8F,$08,$F3      ; pitch high ($0800: 1 kHz)
    .byte $8F,$04,$F2, $8F,$00,$F3      ; sample 0
    .byte $8F,$05,$F2, $8F,$FF,$F3      ; ADSR: on, fast attack and decay
    .byte $8F,$06,$F2, $8F,$2F,$F3      ; ADSR: sustain 1/4, fades
    .byte $8F,$5D,$F2, $8F,$03,$F3      ; sample directory at $0300
    .byte $8F,$5C,$F2, $8F,$00,$F3      ; key off: nothing
    .byte $E4,$F4                       ; mov a, $F4 (port 0)
    .byte $C4,$00                       ; mov $00, a
; @loop ($0244):
    .byte $E4,$F4                       ; mov a, $F4
    .byte $64,$00                       ; cmp a, $00
    .byte $F0,$FA                       ; beq @loop
    .byte $C4,$00                       ; mov $00, a
    .byte $8F,$4C,$F2, $8F,$01,$F3      ; key on voice 0
    .byte $2F,$F0                       ; bra @loop
    .res SPC_START + $100 - SPC_START - (* - SpcCode), $00
    .word $0310, $0310                  ; directory: start, loop
    .res 12, $00
    .byte $B3, $77,$77,$77,$77, $99,$99,$99,$99   ; one block, loops
SpcCodeEnd:

.segment "HEADER"
    .byte "SNES2CPP HELLO       "           ; 21 bytes
    .byte $30                           ; LoROM, FastROM
    .byte $00                           ; ROM only
    .byte $06                           ; 64 KB
    .byte $00                           ; no SRAM
    .byte $01                           ; North America
    .byte $00                           ; licensee
    .byte $00                           ; version
    .word $FFFF, $0000                  ; checksum complement, checksum (fixsum.py)

.segment "VECTORS"
    ; native mode
    .word 0, 0
    .word .loword(EmptyHandler)         ; COP
    .word .loword(EmptyHandler)         ; BRK
    .word .loword(EmptyHandler)         ; ABORT
    .word .loword(NmiStub)              ; NMI
    .word 0
    .word .loword(IrqStub)              ; IRQ
    ; emulation mode
    .word 0, 0
    .word .loword(EmptyHandler)         ; COP
    .word 0
    .word .loword(EmptyHandler)         ; ABORT
    .word .loword(EmptyHandler)         ; NMI
    .word .loword(ResetStub)            ; RESET
    .word .loword(EmptyHandler)         ; IRQ / BRK

; ---- bank $81: video set-up, called with JSL
.segment "BANK1"

InitVideo:
    php
    phb
    phk
    plb                 ; data bank $81
    sep #$20
    rep #$10
    stz $2105           ; mode 0
    lda #$04
    sta $2107           ; BG1 map at VRAM $0400
    stz $210B           ; BG1 tiles at $0000
    lda #$01
    sta $2101           ; sprites 8x8, tiles at $2000
    lda #$11
    sta $212C           ; main screen: BG1, sprites
    lda #$80
    sta $2115           ; VRAM: +1 word after the high byte
    ; BG tiles: DMA channel 0 to $2118/$2119
    stz $2116
    stz $2117
    lda #$01
    sta $4300           ; two registers
    lda #$18
    sta $4301
    ldx #.loword(BgTiles)
    stx $4302
    lda #^BgTiles
    sta $4304
    ldx #BgTilesEnd - BgTiles
    stx $4305
    lda #$01
    sta $420B
    ; the sprite tile at $2000
    ldx #$2000
    stx $2116
    ldx #.loword(SpriteTile)
    stx $4302
    lda #^SpriteTile
    sta $4304
    ldx #32
    stx $4305
    lda #$01
    sta $420B
    ; the map: a border of tile 2, checkerboard (tile 1) inside
    ldx #$0400
    stx $2116
    rep #$20
    ldy #0
@row:
    ldx #0
@col:
    lda #$0001
    cpy #0
    beq @edge
    cpy #27
    beq @edge
    cpx #0
    beq @edge
    cpx #31
    bne @put
@edge:
    lda #$0002
@put:
    sta $2118
    inx
    cpx #32
    bne @col
    iny
    cpy #32
    bne @row
    sep #$20
    ; colours
    stz $2121
    ldx #0
:   lda Palette,x
    sta $2122
    inx
    cpx #PaletteEnd - Palette
    bne :-
    lda #$81
    sta $2121           ; sprite palette 0, colour 1
    lda #$1F
    sta $2122
    lda #$7C
    sta $2122
    ; colour math: add the fixed colour (HDMA'd per line) to the backdrop
    stz $2130
    lda #$20
    sta $2131
    ; HDMA channel 7: one byte per entry to $2132
    stz $4370
    lda #$32
    sta $4371
    ldx #.loword(Gradient)
    stx $4372
    lda #^Gradient
    sta $4374
    plb
    plp
    rtl

BgTiles:
    .res 16, $00                                            ; 0: blank
    .byte $AA,$00, $55,$00, $AA,$00, $55,$00, $AA,$00, $55,$00, $AA,$00, $55,$00   ; 1: checker
    .byte $FF,$FF, $81,$FF, $81,$FF, $81,$FF, $81,$FF, $81,$FF, $81,$FF, $FF,$FF   ; 2: frame
BgTilesEnd:
SpriteTile:
    .byte $FF,$00, $FF,$00, $FF,$00, $FF,$00, $FF,$00, $FF,$00, $FF,$00, $FF,$00
    .res 16, $00
Palette:
    .word $0000, $2108, $7FFF, $03E0
PaletteEnd:
Gradient:
    .repeat 16, i
    .byte 14, $80 | i                   ; 14 lines of more blue each
    .endrepeat
    .byte 0
