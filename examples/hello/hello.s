; hello: tiny original NROM-128 demo for nes2cpp
; START begins, LEFT/RIGHT move the ball. Build: ca65 hello.s && ld65 -C nrom.cfg hello.o -o hello.nes
.segment "HEADER"
  .byte "NES",$1A,1,1,0,0,0,0,0,0,0,0,0,0
.segment "ZEROPAGE"
state: .res 1
frame: .res 1
ptr:   .res 2
px:    .res 1
py:    .res 1
pad:   .res 1
tmp:   .res 1
.segment "BSS"
oam = $0200
.segment "CODE"
Reset:
  sei
  cld
  ldx #$40
  stx $4017
  ldx #$FF
  txs
  inx
  stx $2000
  stx $2001
@vb1: bit $2002
  bpl @vb1
  txa
@clr: sta $00,x
  sta $0300,x
  inx
  bne @clr
@vb2: bit $2002
  bpl @vb2
  jsr LoadPalette
  jsr DrawText
  lda #$80
  sta px
  sta py
  lda #0
  sta $2005
  sta $2005
  lda #%10000000
  sta $2000
  lda #%00011110
  sta $2001
Forever:
  jmp Forever

; Write "HELLO" into the middle of nametable 0
DrawText:
  lda $2002
  lda #$21
  sta $2006
  lda #$CC
  sta $2006
  ldx #0
@dt: lda HelloText,x
  beq @done
  sta $2007
  inx
  bne @dt
@done:
  rts

LoadPalette:
  lda $2002
  lda #$3F
  sta $2006
  lda #$00
  sta $2006
  ldx #0
@lp: lda PaletteData,x
  sta $2007
  inx
  cpx #32
  bne @lp
  rts

NMI:
  pha
  txa
  pha
  tya
  pha
  lda #0
  sta $2003
  lda #>oam
  sta $4014
  jsr ReadPad
  jsr RunState
  inc frame
  lda frame        ; slow horizontal scroll of the text
  lsr a
  sta $2005
  lda #0
  sta $2005
  lda #%10000000
  sta $2000
  pla
  tay
  pla
  tax
  pla
IRQ:
  rti

ReadPad:
  lda #1
  sta $4016
  lda #0
  sta $4016
  ldx #8
@rp: lda $4016
  lsr a
  rol pad
  dex
  bne @rp
  rts

; jump table dispatch via pointer table
RunState:
  lda state
  asl a
  tay
  lda StateTable,y
  sta ptr
  lda StateTable+1,y
  sta ptr+1
  jmp (ptr)

StateTable:
  .word StateTitle, StatePlay, StateOver

StateTitle:
  lda pad
  and #$10
  beq @no
  lda #1
  sta state
  lda #$01         ; beep: pulse 1, duty 50%, constant volume 15
  sta $4015
  lda #$9F
  sta $4000
  lda #$FD
  sta $4002
  lda #$08
  sta $4003
@no: rts

StatePlay:
  lda pad
  and #$01
  beq :+
  inc px
: lda pad
  and #$02
  beq :+
  dec px
: ldy #0
  lda py
  sta oam,y
  lda #1
  sta oam+1,y
  lda #0
  sta oam+2,y
  lda px
  sta oam+3,y
  lda px
  cmp #$F0
  bcc @ok
  lda #2
  sta state
@ok: rts

StateOver:
  ldx #0
@l: lda MsgPtrLo,x
  sta ptr
  lda MsgPtrHi,x
  sta ptr+1
  ldy #0
  lda (ptr),y
  sta tmp
  inx
  cpx #2
  bne @l
  lda #0
  sta state
  rts

MsgPtrLo: .byte <Msg1, <Msg2
MsgPtrHi: .byte >Msg1, >Msg2
Msg1: .byte "GAME",0
Msg2: .byte "OVER",0

HelloText: .byte 2,3,4,4,5,0

PaletteData:
  .byte $0F,$00,$10,$30,$0F,$06,$16,$26,$0F,$09,$19,$29,$0F,$01,$11,$21
  .byte $0F,$00,$10,$30,$0F,$06,$16,$26,$0F,$09,$19,$29,$0F,$01,$11,$21

.segment "VECTORS"
  .word NMI, Reset, IRQ
.segment "CHARS"
  .res 16, $00                                             ; 0 blank
  .byte $3C,$7E,$FF,$FF,$FF,$FF,$7E,$3C, 0,0,0,0,0,0,0,0   ; 1 ball
  .byte $66,$66,$66,$7E,$66,$66,$66,$00, 0,0,0,0,0,0,0,0   ; 2 H
  .byte $7E,$60,$60,$7C,$60,$60,$7E,$00, 0,0,0,0,0,0,0,0   ; 3 E
  .byte $60,$60,$60,$60,$60,$60,$7E,$00, 0,0,0,0,0,0,0,0   ; 4 L
  .byte $3C,$66,$66,$66,$66,$66,$3C,$00, 0,0,0,0,0,0,0,0   ; 5 O
