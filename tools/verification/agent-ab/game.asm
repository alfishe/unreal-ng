; game.asm - bouncing ball demo for the ZX Spectrum 48K
;
; A ball (one bright red attribute cell) bounces around the screen below the
; status line. Every bounce is counted in the status line and remembered in a
; small bounce log (the last LOG_ENTRIES bounce positions, for a future replay
; feature). The frame is paced by an IM 2 interrupt (50 Hz); the ROM is used
; only for its character set.

ATTR            equ $5800
FONT            equ $3C00           ; ROM character set minus 32 * 8
IM2_TABLE       equ $FE00
IM2_HANDLER     equ $FDFD
LOG_ENTRIES     equ 8               ; bounce positions kept in the log
BALL_ATTR       equ $50             ; bright red paper
STATUS_ATTR     equ $47             ; bright white ink on black

                org $8000

start:          di
                ld sp,$FD00
                call setup_im2
                call cls
                ei

main_loop:      halt
                call erase_ball
                call move_ball
                call draw_ball
                call draw_status
                jr main_loop

; ---------------------------------------------------------------------------
; IM 2: a 257-byte vector table of $FD bytes, the handler at $FDFD is EI; RETI.
setup_im2:      ld hl,IM2_TABLE
                ld de,IM2_TABLE+1
                ld bc,256
                ld (hl),$FD
                ldir
                ld hl,IM2_HANDLER
                ld (hl),$FB         ; ei
                inc hl
                ld (hl),$ED         ; reti
                inc hl
                ld (hl),$4D
                ld a,IM2_TABLE/256
                ld i,a
                im 2
                ret

; ---------------------------------------------------------------------------
; Clear pixels and attributes, paint the status line.
cls:            ld hl,$4000
                ld de,$4001
                ld bc,6143
                ld (hl),0
                ldir
                ld hl,ATTR
                ld de,ATTR+1
                ld bc,767
                ld (hl),0
                ldir
                ld hl,ATTR
                ld b,32
cls_status:     ld (hl),STATUS_ATTR
                inc hl
                djnz cls_status
                ret

; ---------------------------------------------------------------------------
; The ball moves one cell every 4th frame; rows 1-23, columns 0-31.
move_ball:      ld hl,speed_cnt
                inc (hl)
                ld a,(hl)
                and 3
                ret nz

                ld a,(ball_x)
                ld hl,ball_dx
                add a,(hl)
                cp 32
                jr c,move_x_ok
                ld a,(hl)           ; hit the left or right wall
                neg
                ld (hl),a
                call log_bounce
                ld a,(ball_x)
move_x_ok:      ld (ball_x),a

                ld a,(ball_y)
                ld hl,ball_dy
                add a,(hl)
                or a
                jr z,move_y_bounce
                cp 24
                jr c,move_y_ok
move_y_bounce:  ld a,(hl)           ; hit the status line or the bottom
                neg
                ld (hl),a
                call log_bounce
                ld a,(ball_y)
move_y_ok:      ld (ball_y),a
                ret

; ---------------------------------------------------------------------------
; Remember the bounce position in the log and count the bounce.
log_bounce:     ld a,(bounce_idx)
                add a,a             ; two bytes an entry: x, y
                ld e,a
                ld d,0
                ld hl,bounce_log
                add hl,de
                ld a,(ball_x)
                ld (hl),a
                inc hl
                ld a,(ball_y)
                ld (hl),a
                ld a,(bounce_idx)
                inc a
                and LOG_ENTRIES*2-1
                ld (bounce_idx),a
                ld hl,(score)
                inc hl
                ld (score),hl
                ret

; ---------------------------------------------------------------------------
erase_ball:     ld c,0
                jr put_ball
draw_ball:      ld c,BALL_ATTR
put_ball:       ld a,(ball_y)       ; HL = ATTR + y * 32 + x
                ld l,a
                ld h,0
                add hl,hl
                add hl,hl
                add hl,hl
                add hl,hl
                add hl,hl
                ld a,(ball_x)
                ld e,a
                ld d,0
                add hl,de
                ld de,ATTR
                add hl,de
                ld (hl),c
                ret

; ---------------------------------------------------------------------------
; Status line: "BOUNCES 00000" at row 0.
draw_status:    ld hl,(score)
                ld ix,score_txt
                ld de,10000
                call put_digit
                ld de,1000
                call put_digit
                ld de,100
                call put_digit
                ld de,10
                call put_digit
                ld de,1
                call put_digit
                ld (ix+0),0
                ld hl,label_txt
                ld de,$4000
                call print_str
                ld hl,score_txt
                ld de,$4008
                jp print_str

; HL = value, DE = power of ten; writes one ASCII digit at (IX), IX + 1.
put_digit:      ld a,'0'-1
put_digit_loop: inc a
                or a
                sbc hl,de
                jr nc,put_digit_loop
                add hl,de
                ld (ix+0),a
                inc ix
                ret

; HL = zero-terminated text, DE = screen address of the first cell.
print_str:      ld a,(hl)
                or a
                ret z
                push hl
                push de
                ld l,a
                ld h,0
                add hl,hl
                add hl,hl
                add hl,hl
                ld bc,FONT
                add hl,bc
                ld b,8
print_line:     ld a,(hl)
                ld (de),a
                inc hl
                inc d
                djnz print_line
                pop de
                pop hl
                inc hl
                inc e
                jr print_str

label_txt:      db "BOUNCES ",0

; ---------------------------------------------------------------------------
; Variables
ball_x:         db 16
ball_y:         db 12
speed_cnt:      db 0
bounce_idx:     db 0
score:          dw 0
bounce_log:     ds LOG_ENTRIES*2
score_txt:      ds 8
ball_dx:        db 1
ball_dy:        db 1

end_of_program:
