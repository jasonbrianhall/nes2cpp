; fireworks: original NROM-128 demo for nes2cpp.
; "Welcome to nes2cpp!" scrolls along the bottom (a sprite-0 split keeps the
; sky still); A and B launch two kinds of fireworks.
;
; Build: python3 make_chr.py && ca65 fireworks.s && ld65 -C nrom.cfg fireworks.o -o fireworks.nes

MAXP    = 56            ; particles (sprite 0 is the split marker, 7 more spare)
GRAVITY = 4             ; added to vy (8.8 fixed point) every frame
P_ROCKET = 1
P_SPARK  = 2
oam     = $0200

.segment "HEADER"
  .byte "NES",$1A,1,1,$01,0,0,0,0,0,0,0,0,0     ; NROM-128, vertical mirroring

.segment "ZEROPAGE"
nmi_ready: .res 1
frame:     .res 1
scroll_lo: .res 1
scroll_hi: .res 1       ; nametable (0/1) of the marquee scroll
pad:       .res 1
pad_new:   .res 1
seed:      .res 2
tmp:       .res 1
tmp2:      .res 1
kind:      .res 1
count:     .res 1
rot:       .res 1
bx:        .res 1
by:        .res 1
pal:       .res 1
saved_x:   .res 1
ptr:       .res 2

.segment "BSS"
p_type: .res MAXP
p_xl:   .res MAXP
p_xh:   .res MAXP
p_yl:   .res MAXP
p_yh:   .res MAXP
p_vxl:  .res MAXP
p_vxh:  .res MAXP
p_vyl:  .res MAXP
p_vyh:  .res MAXP
p_life: .res MAXP
p_attr: .res MAXP
p_kind: .res MAXP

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
  stx $4010
@vb1: bit $2002
  bpl @vb1
  txa
@clr: sta $00,x
  sta $0300,x
  sta $0400,x
  sta $0500,x
  sta $0600,x
  sta $0700,x
  inx
  bne @clr
  lda #$FF                ; hide every sprite
@hide: sta oam,x
  inx
  bne @hide
@vb2: bit $2002
  bpl @vb2

  lda #$E1
  sta seed
  lda #$AC
  sta seed+1
  jsr LoadPalette
  jsr DrawScreen
  lda #$09                ; pulse 1 + noise
  sta $4015
  jsr BuildOAM

@vb3: bit $2002
  bpl @vb3
  lda #0
  sta $2005
  sta $2005
  lda #%10000000          ; NMI on
  sta $2000
  lda #%00011110          ; show background and sprites
  sta $2001

; ---------------------------------------------------------------- main loop
Main:
@wait: lda nmi_ready
  beq @wait
  lda #0
  sta nmi_ready
  jsr ReadPad
  jsr HandleInput
  jsr UpdateParticles
  jsr BuildOAM
  inc scroll_lo           ; marquee moves 1 px per frame
  bne @split
  lda scroll_hi
  eor #1
  sta scroll_hi
@split:                   ; sprite 0 sits on the line above the marquee
@s0clr: bit $2002
  bvs @s0clr
@s0set: bit $2002
  bvc @s0set
  lda scroll_lo
  sta $2005
  lda #0
  sta $2005
  lda scroll_hi
  ora #%10000000
  sta $2000
  jmp Main

NMI:
  pha
  bit $2002
  lda #0
  sta $2003
  lda #>oam
  sta $4014
  lda #0
  sta $2005
  sta $2005
  lda #%10000000          ; the sky: nametable 0, no scroll
  sta $2000
  inc frame
  lda #1
  sta nmi_ready
  pla
IRQ:
  rti

; ---------------------------------------------------------------- input
ReadPad:
  lda pad
  eor #$FF
  sta tmp
  lda #1
  sta $4016
  lda #0
  sta $4016
  ldx #8
@l: lda $4016
  lsr a
  rol pad
  dex
  bne @l
  lda pad
  and tmp
  sta pad_new             ; buttons pressed this frame (A = $80, B = $40)
  rts

HandleInput:
  lda pad_new
  bpl @noA
  lda #0
  jsr Launch
@noA:
  lda pad_new
  and #$40
  beq @noB
  lda #1
  jsr Launch
@noB:
  rts

; 16-bit Galois LFSR; returns a random byte in A (uses Y)
Rand:
  ldy #8
  lda seed
@l: asl a
  rol seed+1
  bcc @s
  eor #$39
@s: dey
  bne @l
  sta seed
  rts

; X = a free particle slot, carry set when there is none
FindFree:
  ldx #MAXP-1
@l: lda p_type,x
  beq @found
  dex
  bpl @l
  sec
  rts
@found:
  clc
  rts

; A = kind (0 = A button, 1 = B button)
Launch:
  sta kind
  lda frame               ; the player's timing stirs the random numbers
  eor seed
  ora #1
  sta seed
  jsr FindFree
  bcs @done
  lda #P_ROCKET
  sta p_type,x
  lda kind
  sta p_kind,x
  sta p_attr,x            ; rocket: palette 0 or 1
  jsr Rand                ; x = 32..222
  and #$7F
  sta tmp
  jsr Rand
  and #$3F
  clc
  adc tmp
  adc #32
  sta p_xh,x
  lda #0
  sta p_xl,x
  sta p_yl,x
  sta p_vxl,x
  sta p_vxh,x
  lda #216
  sta p_yh,x
  jsr Rand                ; vy = -3.0 .. -2.5 px/frame
  and #$7F
  sta p_vyl,x
  lda #$FD
  sta p_vyh,x
  jsr Rand                ; flies 40..55 frames
  and #$0F
  clc
  adc #40
  sta p_life,x
  lda #$84                ; whistle: pulse with a rising sweep
  sta $4000
  lda #$AB
  sta $4001
  lda #$A0
  sta $4002
  lda #$09
  sta $4003
@done:
  rts

; The rocket in slot X explodes. X is kept.
Burst:
  stx saved_x
  lda p_xh,x
  sta bx
  lda p_yh,x
  sta by
  lda p_kind,x
  sta kind
  lda #0
  sta p_type,x
  jsr Rand
  and #1
  ldy kind
  beq @a
  ora #2                  ; B bursts use sprite palettes 2/3, A bursts 0/1
@a: sta pal
  lda kind
  beq @ring
  lda #16
  sta count
  jsr BurstStar
  jmp @sound
@ring:
  lda #12
  sta count
  jsr BurstRing
@sound:
  lda #$0A                ; boom: decaying noise
  sta $400C
  lda kind
  clc
  adc #$0C
  sta $400E
  lda #$08
  sta $400F
  ldx saved_x
  rts

BurstRing:
  ldy count
  dey
  sty tmp2
@l: jsr NewSpark
  bcs @done
  ldy tmp2
  lda RingA_VXL,y
  sta p_vxl,x
  lda RingA_VXH,y
  sta p_vxh,x
  lda RingA_VYL,y
  sta p_vyl,x
  lda RingA_VYH,y
  sta p_vyh,x
  dec tmp2
  bpl @l
@done:
  rts

BurstStar:
  ldy count
  dey
  sty tmp2
@l: jsr NewSpark
  bcs @done
  ldy tmp2
  lda StarB_VXL,y
  sta p_vxl,x
  lda StarB_VXH,y
  sta p_vxh,x
  lda StarB_VYL,y
  sta p_vyl,x
  lda StarB_VYH,y
  sta p_vyh,x
  dec tmp2
  bpl @l
@done:
  rts

; A spark at (bx, by) in slot X; carry set when there is no room
NewSpark:
  jsr FindFree
  bcs @full
  lda #P_SPARK
  sta p_type,x
  lda bx
  sta p_xh,x
  lda by
  sta p_yh,x
  lda #$80
  sta p_xl,x
  sta p_yl,x
  lda pal
  sta p_attr,x
  jsr Rand                ; lives 44..59 frames
  and #$0F
  clc
  adc #44
  sta p_life,x
  clc
@full:
  rts

; ---------------------------------------------------------------- particles
UpdateParticles:
  ldx #MAXP-1
@loop:
  lda p_type,x
  bne @live
  jmp @next
@live:
  clc                     ; x += vx; gone if it leaves the screen sideways
  lda p_xl,x
  adc p_vxl,x
  sta p_xl,x
  lda p_xh,x
  adc p_vxh,x
  sta p_xh,x
  lda p_vxh,x
  bmi @xneg
  bcs @kill
  bcc @xok
@xneg:
  bcc @kill
@xok:
  clc                     ; y += vy
  lda p_yl,x
  adc p_vyl,x
  sta p_yl,x
  lda p_yh,x
  adc p_vyh,x
  sta p_yh,x
  lda p_vyh,x
  bmi @yneg
  bcs @kill
  bcc @yok
@yneg:
  bcc @kill
@yok:
  lda p_yh,x
  cmp #232
  bcs @kill
  clc                     ; gravity
  lda p_vyl,x
  adc #GRAVITY
  sta p_vyl,x
  lda p_vyh,x
  adc #0
  sta p_vyh,x
  dec p_life,x
  bne @next
  lda p_type,x
  cmp #P_ROCKET
  bne @kill
  jsr Burst
  jmp @next
@kill:
  lda #0
  sta p_type,x
@next:
  dex
  bmi @done
  jmp @loop
@done:
  rts

; Sprite 0 marks the split; the particles fill the rest of OAM, starting at
; a different one each frame so that more than 8 on a line flicker evenly.
BuildOAM:
  lda #199                ; sprite 0: on the line (tile 5) at row 25, behind it
  sta oam
  lda #5
  sta oam+1
  lda #$20
  sta oam+2
  lda #240
  sta oam+3
  ldy #4
  ldx rot
  lda #MAXP
  sta count
@loop:
  lda p_type,x
  beq @skip
  lda p_xh,x
  cmp #3
  bcc @skip
  lda p_life,x            ; dying sparks flicker
  cmp #10
  bcs @vis
  txa
  eor frame
  lsr a
  bcs @skip
@vis:
  lda p_yh,x
  sec
  sbc #4
  sta oam,y
  lda p_type,x
  cmp #P_ROCKET
  bne @spark
  lda #4
  bne @tile
@spark:
  lda p_life,x
  cmp #24
  lda #1
  bcs @tile
  lda p_life,x
  cmp #10
  lda #2
  bcs @tile
  lda #3
@tile:
  sta oam+1,y
  lda p_attr,x
  sta oam+2,y
  lda p_xh,x
  sec
  sbc #3
  sta oam+3,y
  iny
  iny
  iny
  iny
  beq @full
@skip:
  inx
  cpx #MAXP
  bcc @nowrap
  ldx #0
@nowrap:
  dec count
  bne @loop
  lda #$FF                ; hide the unused sprites
@hide:
  sta oam,y
  iny
  bne @hide
@full:
  lda rot
  clc
  adc #7
  cmp #MAXP
  bcc @r
  sbc #MAXP
@r: sta rot
  rts

; ---------------------------------------------------------------- screen
LoadPalette:
  lda $2002
  lda #$3F
  sta $2006
  lda #$00
  sta $2006
  ldx #0
@l: lda Palette,x
  sta $2007
  inx
  cpx #32
  bne @l
  rts

DrawScreen:
  lda $2002               ; clear both nametables
  lda #$20
  sta $2006
  lda #$00
  sta $2006
  tax
  ldy #8
@clr: sta $2007
  inx
  bne @clr
  dey
  bne @clr

  ldx #48                 ; stars in the sky (nametable 0, rows 1-22)
@star:
  jsr Rand
  and #3
  beq @star0
  cmp #3
  beq @star
  sta tmp                 ; high byte 1 or 2
  jsr Rand
  ldy tmp
  cpy #2
  bne @place
  cmp #$E0                ; row 23 and below stay clear
  bcs @star
  bcc @place
@star0:
  jsr Rand
  cmp #$20                ; row 0 stays clear
  bcc @star
  ldy #0
  sty tmp
@place:
  sta tmp2
  lda $2002
  lda tmp
  ora #$20
  sta $2006
  lda tmp2
  sta $2006
  jsr Rand
  and #1
  clc
  adc #6
  sta $2007
  dex
  bne @star

  lda #$23                ; the line at row 25, in both nametables
  jsr DrawLine
  lda #$27
  jsr DrawLine

  lda #$23                ; messages at row 27
  ldx #$66
  ldy #<Welcome
  jsr DrawText
  lda #$27
  ldx #$63
  ldy #<Press
  jsr DrawText

  lda #$23                ; rows 24-29 use background palette 1
  jsr DrawAttr
  lda #$27
  jsr DrawAttr
  rts

; A = $23 or $27
DrawLine:
  ldx $2002
  sta $2006
  ldx #$20
  stx $2006
  lda #5
@l: sta $2007
  dex
  bne @l
  rts

DrawAttr:
  ldx $2002
  sta $2006
  ldx #$F0
  stx $2006
  lda #$55
  ldx #16
@l: sta $2007
  dex
  bne @l
  rts

; PPU address A:X, Y = low byte of a zero-terminated string in page >Texts
DrawText:
  bit $2002
  sta $2006
  stx $2006
  sty ptr
  lda #>Texts
  sta ptr+1
  ldy #0
@l: lda (ptr),y
  beq @done
  sta $2007
  iny
  bne @l
@done:
  rts

.segment "RODATA"
.align 256
Texts:
Welcome: .byte "Welcome to nes2cpp!", 0
Press:   .byte "Press A or B for fireworks", 0

Palette:
  .byte $0F,$00,$10,$30, $0F,$11,$21,$28, $0F,$00,$10,$30, $0F,$00,$10,$30
  .byte $0F,$16,$27,$30, $0F,$1A,$2A,$30, $0F,$12,$22,$30, $0F,$14,$24,$30

; A: 12-spark ring, 1.25 px/frame
RingA_VXL: .byte $40,$15,$A0,$00,$60,$EB,$C0,$EB,$60,$00,$A0,$15
RingA_VXH: .byte $01,$01,$00,$00,$FF,$FE,$FE,$FE,$FF,$00,$00,$01
RingA_VYL: .byte $00,$A0,$15,$40,$15,$A0,$00,$60,$EB,$C0,$EB,$60
RingA_VYH: .byte $00,$00,$01,$01,$01,$00,$00,$FF,$FE,$FE,$FE,$FF
; B: 16-spark star, alternating 2.0 / 1.0 px/frame
StarB_VXL: .byte $00,$ED,$6A,$62,$00,$9E,$96,$13,$00,$13,$96,$9E,$00,$62,$6A,$ED
StarB_VXH: .byte $02,$00,$01,$00,$00,$FF,$FE,$FF,$FE,$FF,$FE,$FF,$00,$00,$01,$00
StarB_VYL: .byte $00,$62,$6A,$ED,$00,$ED,$6A,$62,$00,$9E,$96,$13,$00,$13,$96,$9E
StarB_VYH: .byte $00,$00,$01,$00,$02,$00,$01,$00,$00,$FF,$FE,$FF,$FE,$FF,$FE,$FF

.segment "VECTORS"
  .word NMI, Reset, IRQ

.segment "CHARS"
  .incbin "fireworks.chr"
