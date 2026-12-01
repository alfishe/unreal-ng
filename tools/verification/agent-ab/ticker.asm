; ticker.asm - a message ticker for the ZX Spectrum 48K (agent benchmark, Act 3)
;
; A clock counts seconds on the top line; every two seconds the next message of a list is shown, upper-cased and
; centred, on row 22. The frame is paced by an IM 2 interrupt (50 Hz); the ROM is used only for its character set.
;
; The planted defect: show_msg copies a message into a 16-byte buffer on the stack with the message's own length.
; The ninth message is 18 characters long, so the copy runs over the buffer into show_msg's return address ("00" of
; "004300": #3030); its RET jumps into the ROM, which ends in a reset: about 18 s in, the machine shows the
; "1982 Sinclair Research Ltd" screen (on a 48K, a 128K and a Pentagon alike) and the ROM has cleared the RAM - the
; program, its stack and every trace of the jump are gone. The agent gets only the snapshot.

ATTR            equ $5800
FONT            equ $3C00           ; ROM character set minus 32 * 8
IM2_TABLE       equ $FE00
IM2_HANDLER     equ $FDFD
SHOW_EVERY      equ 100             ; frames between two messages
BUF_LEN         equ 16              ; show_msg's buffer on the stack
MSG_ROW         equ 22
TEXT_ATTR       equ $47             ; bright white ink on black
MSG_ATTR        equ $46             ; bright yellow ink on black

                org $8000

start:          di
                ld sp,$FD00
                ld hl,0                     ; the clock and the list from the start
                ld (seconds),hl
                ld a,50
                ld (sub_cnt),a
                ld a,SHOW_EVERY
                ld (show_cnt),a
                ld a,-1
                ld (msg_idx),a
                call setup_im2
                call cls
                ei

main_loop:      halt
                call tick_clock
                ld hl,show_cnt
                dec (hl)
                jr nz,main_loop
                ld (hl),SHOW_EVERY
                call next_message
                jr main_loop

; --- interrupts ---------------------------------------------------------------------------------------------------

setup_im2:      ld hl,IM2_TABLE
                ld de,IM2_TABLE+1
                ld bc,256
                ld (hl),high IM2_HANDLER
                ldir
                ld a,$C3                    ; JP isr
                ld (IM2_HANDLER),a
                ld hl,isr
                ld (IM2_HANDLER+1),hl
                ld a,high IM2_TABLE
                ld i,a
                im 2
                ret

isr:            push af
                push hl
                ld hl,(frames)
                inc hl
                ld (frames),hl
                pop hl
                pop af
                ei
                reti

; --- the clock ----------------------------------------------------------------------------------------------------

tick_clock:     ld hl,sub_cnt               ; 50 frames make a second
                dec (hl)
                ret nz
                ld (hl),50
                ld hl,(seconds)
                inc hl
                ld (seconds),hl
                ; "TIME nnnn" at row 0, column 0
                ld de,clock_txt+5
                call put_dec4
                ld hl,clock_txt
                ld c,9
                ld de,0                     ; row 0, column 0
                jp print_n

put_dec4:       ; HL = value, DE = where its four decimal digits go
                ld bc,-1000
                call .digit
                ld bc,-100
                call .digit
                ld bc,-10
                call .digit
                ld bc,-1
.digit:         ld a,'0'-1
.count:         inc a
                add hl,bc
                jr c,.count
                sbc hl,bc
                ld (de),a
                inc de
                ret

; --- messages -----------------------------------------------------------------------------------------------------

next_message:   ld a,(msg_idx)              ; the next message of the list, round and round
                inc a
                cp MSG_COUNT
                jr c,.inrange
                xor a
.inrange:       ld (msg_idx),a
                add a,a
                ld e,a
                ld d,0
                ld hl,msg_table
                add hl,de
                ld a,(hl)
                inc hl
                ld h,(hl)
                ld l,a
                call show_msg
                ret

show_msg:       ; HL = a message: its length, then the text. Shown upper-cased and centred on row MSG_ROW
                ex de,hl
                ld hl,-BUF_LEN
                add hl,sp
                ld sp,hl                    ; the buffer on the stack
                ex de,hl                    ; HL = message, DE = buffer
                ld c,(hl)
                ld b,0
                inc hl
                push bc                     ; the length
                ldir                        ; the text into the buffer
                pop bc
                ld hl,0
                add hl,sp                   ; HL = buffer
                push hl
                ld b,c
.upper:         ld a,(hl)
                cp 'a'
                jr c,.keep
                cp 'z'+1
                jr nc,.keep
                sub 32
                ld (hl),a
.keep:          inc hl
                djnz .upper
                call clear_msg_row
                pop hl
                ld a,32                     ; column (32 - length) / 2
                sub c
                srl a
                ld e,a
                ld d,MSG_ROW
                call print_n
                ld hl,BUF_LEN
                add hl,sp
                ld sp,hl
                ret

clear_msg_row:  ; row MSG_ROW: pixels off, message colours
                push bc
                ld hl,$5000 + ((MSG_ROW - 16) * 32)
                ld b,8
.line:          push bc
                push hl
                ld b,32
.byte:          ld (hl),0
                inc hl
                djnz .byte
                pop hl
                inc h
                pop bc
                djnz .line
                ld hl,ATTR + MSG_ROW * 32
                ld b,32
.attr:          ld (hl),MSG_ATTR
                inc hl
                djnz .attr
                pop bc
                ret

; --- the screen ---------------------------------------------------------------------------------------------------

cls:            ld hl,$4000
                ld de,$4001
                ld bc,6143
                ld (hl),0
                ldir
                ld hl,ATTR
                ld de,ATTR+1
                ld bc,767
                ld (hl),TEXT_ATTR
                ldir
                xor a
                out ($FE),a
                ret

print_n:        ; HL = text, C = characters, D = row, E = column
                ld a,c
                or a
                ret z
.char:          push bc
                push de
                push hl
                ld a,(hl)
                call put_char
                pop hl
                pop de
                pop bc
                inc hl
                inc e
                dec c
                jr nz,.char
                ret

put_char:       ; A = character, D = row, E = column
                push af
                ld a,d                      ; screen address of the cell: 010T T000 RRRC CCCC
                and $18
                or $40
                ld h,a
                ld a,d
                and 7
                rrca
                rrca
                rrca
                or e
                ld l,a
                pop af
                push hl
                ld l,a
                ld h,0
                add hl,hl
                add hl,hl
                add hl,hl
                ld de,FONT
                add hl,de
                ex de,hl                    ; DE = the glyph
                pop hl
                ld b,8
.row:           ld a,(de)
                ld (hl),a
                inc de
                inc h
                djnz .row
                ret

; --- data ---------------------------------------------------------------------------------------------------------

msg_table:      dw msg_0, msg_1, msg_2, msg_3, msg_4, msg_5, msg_6, msg_7, msg_8, msg_9, msg_10, msg_11
MSG_COUNT       equ ($ - msg_table) / 2

msg_0:          db 5, "hello"
msg_1:          db 14, "welcome aboard"
msg_2:          db 11, "zx spectrum"
msg_3:          db 9, "48k ready"
msg_4:          db 14, "press no keys!"
msg_5:          db 8, "tick tok"
msg_6:          db 12, "all is quiet"
msg_7:          db 15, "nothing to see."
msg_8:          db 18, "high score: 004300"
msg_9:          db 10, "just kidd."
msg_10:         db 7, "goodbye"
msg_11:         db 15, "and round again"

clock_txt:      db "TIME 0000"
frames:         dw 0
seconds:        dw 0
sub_cnt:        db 50
show_cnt:       db SHOW_EVERY
msg_idx:        db -1

end_of_program:
