; Act 5 of the agent benchmark (README.md): a high-score table with name entry, ZX Spectrum 48K.
;
; Each round offers a score and a time bonus (500, down by one every frame until ENTER); letters and SPACE type the
; name, CAPS SHIFT + 0 deletes, ENTER adds the bonus to the score and puts it in the table when it is high enough.
; The planted defect is in on_delete: the "name is empty" guard tests the sign instead of zero (JP M instead of
; JP Z), so DELETE on an empty name takes name_len from 0 to 255. The space it clears lands at name_buf + 255, the
; bonus's high byte, and the next letter typed goes there too (name_len 255 is not 8, the "full" test lets it
; through), then the length wraps to 0: the bonus jumps by thousands and the name loses its first letter. The bonus
; is written every frame, so a write watch on it stops every frame; only DELETE once more than there are letters
; triggers it, once in the tester's session (bug.rzx). A fix is one byte at the JP.

                org $8000

start:          di
                ld sp, stack_top
                ld a, 7
                out (#FE), a
                call cls
                ld a, 0
                ld (round), a
                im 1
                ei
                call new_round

main:           halt
                call tick_bonus
                call scan_key           ; A = key code, 0 when none
                ld hl, last_key
                cp (hl)
                jr z, main              ; held: one press per key
                ld (hl), a
                or a
                jr z, main
                call on_key
                jr main

; --- keys ------------------------------------------------------------------------------------------------------

KEY_ENTER       equ 13
KEY_DELETE      equ 8

; A = code of the first key down (CAPS SHIFT + 0 = KEY_DELETE), 0 when none
scan_key:       ld a, #FE
                in a, (#FE)
                cpl
                and 1
                ld (caps), a
                ld hl, key_table
                ld bc, #FEFE
.row:           in a, (c)
                cpl
                and #1F
                ld e, 5
.bit:           rra
                jr c, .down
.next:          inc hl
                dec e
                jr nz, .bit
                rlc b
                jr c, .row
                xor a
                ret
.down:          ld d, a
                ld a, (hl)
                or a
                jr z, .skip             ; a shift key
                cp '0'
                ret nz
                ld a, (caps)
                or a
                ld a, KEY_DELETE
                ret nz
                ld a, '0'
                ret
.skip:          ld a, d
                jr .next

on_key:         cp KEY_ENTER
                jp z, on_enter
                cp KEY_DELETE
                jp z, on_delete
                cp 'A'
                jr nc, .type
                cp ' '
                ret nz
.type:          ld c, a
                ld a, (name_len)
                cp 8
                ret z                   ; full
                ld e, a
                ld d, 0
                ld hl, name_buf
                add hl, de
                ld (hl), c
                inc a
                ld (name_len), a
                jp draw_name

on_delete:      ld a, (name_len)
                or a
                jp m, .empty            ; DEFECT: the empty test is JP Z (an empty name has length 0, not < 0)
                dec a
                ld (name_len), a
                ld e, a
                ld d, 0
                ld hl, name_buf
                add hl, de
                ld (hl), ' '
.empty:         jp draw_name

on_enter:       ld hl, (score)
                ld de, (bonus)
                add hl, de
                ld (score), hl
                call insert_score
                ld a, (round)
                inc a
                and 15
                ld (round), a
                jp new_round

; The time bonus: down by one every frame, shown under the score
tick_bonus:     ld hl, (bonus)
                ld a, h
                or l
                jr z, .show
                dec hl
                ld (bonus), hl
.show:          ld bc, #0D02
                ld hl, msg_bonus
                call print_at
                ld hl, (bonus)
                jp print_num

; --- the table -------------------------------------------------------------------------------------------------

ENTRY           equ 10                  ; 8 name bytes, the score (16 bit)
ENTRIES         equ 5

; Puts name_buf with this round's score into the table when it beats an entry
insert_score:   ld hl, (score)
                ld ix, table
                ld b, ENTRIES
.find:          ld e, (ix + 8)
                ld d, (ix + 9)
                ex de, hl
                or a
                sbc hl, de              ; entry - score
                ex de, hl
                jr c, .here             ; the score beats it
                ld de, ENTRY
                add ix, de
                djnz .find
                ret
.here:          ; move the entries from here down by one (the last one drops out)
                push ix
                ld a, b
                dec a
                jr z, .copy
                ld hl, 0
                ld de, ENTRY
.size:          add hl, de
                dec a
                jr nz, .size
                ld b, h
                ld c, l
                ld hl, table + ENTRY * (ENTRIES - 1) - 1
                ld de, table + ENTRY * ENTRIES - 1
                lddr
.copy:          pop de
                ld hl, name_buf
                ld bc, 8
                ldir
                ld hl, (score)
                ex de, hl
                ld (hl), e
                inc hl
                ld (hl), d
                ret

new_round:      ld a, (round)
                add a, a
                ld e, a
                ld d, 0
                ld hl, scores
                add hl, de
                ld a, (hl)
                inc hl
                ld h, (hl)
                ld l, a
                ld (score), hl
                ld hl, 500
                ld (bonus), hl
                ld hl, name_buf
                ld b, 8
.clear:         ld (hl), ' '
                inc hl
                djnz .clear
                xor a
                ld (name_len), a
                call draw_table
                ld bc, #0C02
                ld hl, msg_score
                call print_at
                ld hl, (score)
                call print_num
                ld bc, #0E02
                ld hl, msg_name
                call print_at
                ld bc, #1402
                ld hl, msg_help
                call print_at
                jp draw_name

draw_table:     ld bc, #0102
                ld hl, msg_title
                call print_at
                ld ix, table
                ld bc, #0302
                ld a, '1'
.entry:         push af
                push bc
                call at
                pop bc
                pop af
                push af
                call print_char
                ld a, '.'
                call print_char
                ld a, ' '
                call print_char
                push ix
                pop hl
                ld e, 8
.name:          ld a, (hl)
                call print_char
                inc hl
                dec e
                jr nz, .name
                ld a, ' '
                call print_char
                ld l, (ix + 8)
                ld h, (ix + 9)
                call print_num
                ld de, ENTRY
                add ix, de
                inc b
                pop af
                inc a
                cp '1' + ENTRIES
                jr nz, .entry
                ret

draw_name:      ld bc, #0E13
                call at
                ld hl, name_buf
                ld e, 8
.char:          ld a, (hl)
                cp ' '
                jr nz, .show
                ld a, '.'
.show:          call print_char
                inc hl
                dec e
                jr nz, .char
                ret

; --- printing (the ROM font) -----------------------------------------------------------------------------------

cls:            ld hl, #4000
                ld de, #4001
                ld bc, 6144
                ld (hl), 0
                ldir
                ld (hl), #38
                ld bc, 767
                ldir
                ret

; B = row, C = column: the next character goes there
at:             ld a, b
                and #18
                or #40
                ld h, a
                ld a, b
                and 7
                rrca
                rrca
                rrca
                or c
                ld l, a
                ld (cursor), hl
                ret

; HL = zero-terminated text at row B, column C
print_at:       push hl
                call at
                pop hl
.loop:          ld a, (hl)
                or a
                ret z
                call print_char
                inc hl
                jr .loop

print_char:     push hl
                push de
                push bc
                ld l, a
                ld h, 0
                add hl, hl
                add hl, hl
                add hl, hl
                ld de, #3C00            ; the ROM font, from character 32 at #3D00
                add hl, de
                ld de, (cursor)
                ld b, 8
.line:          ld a, (hl)
                ld (de), a
                inc hl
                inc d
                djnz .line
                ld hl, (cursor)
                inc l
                ld (cursor), hl
                pop bc
                pop de
                pop hl
                ret

; HL as 5 decimal digits
print_num:      push bc
                ld de, 10000
                call .digit
                ld de, 1000
                call .digit
                ld de, 100
                call .digit
                ld de, 10
                call .digit
                ld a, l
                add a, '0'
                call print_char
                pop bc
                ret
.digit:         ld a, '0' - 1
.sub:           inc a
                or a
                sbc hl, de
                jr nc, .sub
                add hl, de
                jp print_char

msg_title:      db "HIGH SCORES", 0
msg_score:      db "YOUR SCORE: ", 0
msg_bonus:      db "TIME BONUS: ", 0
msg_name:       db "ENTER YOUR NAME: ", 0
msg_help:       db "ENTER=DONE  CAPS+0=DELETE", 0

; Codes by half-row (#FEFE .. #7FFE), bit 0 first; 0 = a shift key
key_table:      db 0, "ZXCV"
                db "ASDFG"
                db "QWERT"
                db "12345"
                db "09876"
                db "POIUY"
                db KEY_ENTER, "LKJH"
                db " ", 0, "MNB"

scores:         dw 1250, 3400, 4200, 800, 2750, 1900, 600, 3100
                dw 2200, 3900, 1500, 2600, 4400, 700, 3600, 2900

round:          db 0
score:          dw 0
last_key:       db 0
caps:           db 0
cursor:         dw #4000
name_len:       db 0

                ds #8300 - $, 0
name_buf:       ds 8, ' '
                ds #83FE - $, 0
bonus:          dw 0                    ; name_buf + 254: its high byte is name_buf + 255

table:          db "SPECTRUM"
                dw 5000
                db "SINCLAIR"
                dw 4000
                db "SPEC-48K"
                dw 3000
                db "Z80 CPU "
                dw 2000
                db "ROM 1982"
                dw 1000

                ds 64, 0
stack_top:
