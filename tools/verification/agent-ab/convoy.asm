; convoy.asm - a shoot-'em-up demo for the ZX Spectrum 48K (agent benchmark, Act 4)
;
; The demo plays itself: the ship on the bottom row follows the lowest enemy of the convoy and shoots; an enemy that
; reaches the bottom row on the ship's column rams it (a life lost); now and then a bonus falls and is picked up at the
; bottom. Everything is drawn in attributes on a scrolling terrain strip (a 36 KB map); the ROM is used only for its
; character set. When the lives run out the demo gives five new ones and goes on.
;
; The planted defect: hit_test checks the bullet against NUM_ENEMIES + 1 entries of OBJ_SIZE bytes, the bonus being
; the last ("the bonus can be shot too"). But the bonus has no hit points: its entry is two bytes, x and y, and the
; third byte is `lives`. A bullet that hits the bonus takes a life away. The status line writes `lives` every frame
; (it clamps it to one digit), so a write watch on it stops every frame; the demo loses lives the right way too. The
; agent gets only the snapshot.

ATTR            equ $5800
FONT            equ $3C00           ; ROM character set minus 32 * 8
IM2_TABLE       equ $FE00
IM2_HANDLER     equ $FDFD
TERRAIN_ROW     equ 2
FIELD_TOP       equ 3
FIELD_BOTTOM    equ 21              ; the ship's row
NUM_ENEMIES     equ 8
OBJ_SIZE        equ 3               ; an enemy: x, y, hit points
ENEMY_HP        equ 2
START_LIVES     equ 5
BONUS_FIRST     equ 1500            ; frames to the first bonus
BONUS_EVERY     equ 900             ; frames between two bonuses
MAP_ROWS        equ 1152            ; terrain rows of 32 attributes
SCROLL_EVERY    equ 4               ; frames per terrain row

TEXT_ATTR       equ $47             ; bright white ink on black
FIELD_ATTR      equ $00
ENEMY_ATTR      equ $50             ; bright red paper
BONUS_ATTR      equ $60             ; bright green paper
BULLET_ATTR     equ $70             ; bright yellow paper
SHIP_ATTR       equ $68             ; bright cyan paper

                org $6000

start:          di
                ld sp,$FD00
                call init_game
                call setup_im2
                call cls
                ei

main_loop:      halt
                ld hl,(frames)
                inc hl
                ld (frames),hl
                call move_ship
                call fire
                call move_bullet
                call move_enemies
                call move_bonus
                call check_lives
                call scroll_terrain
                call draw_field
                call draw_status
                jr main_loop

; --- set-up -------------------------------------------------------------------------------------------------------

init_game:      ld hl,0
                ld (score),hl
                ld (frames),hl
                ld (map_pos),hl
                ld hl,$ACE1
                ld (seed),hl
                ld hl,BONUS_FIRST
                ld (bonus_timer),hl
                ld a,SCROLL_EVERY
                ld (map_sub),a
                ld a,16
                ld (ship_x),a
                xor a
                ld (bullet_y),a
                ld (bonus_y),a
                ld (bonus_x),a
                ld a,START_LIVES
                ld (lives),a
                ld ix,enemies               ; the convoy spread over the field
                ld b,NUM_ENEMIES
                ld c,FIELD_TOP
.enemy:         call respawn_ix
                ld (ix+1),c
                inc c
                inc c
                ld de,OBJ_SIZE
                add ix,de
                djnz .enemy
                ret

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

isr:            ei
                reti

; --- the game -----------------------------------------------------------------------------------------------------

rnd:            ; HL = the next xorshift value, A = L
                ld hl,(seed)
                ld a,h
                rra
                ld a,l
                rra
                xor h
                ld h,a
                ld a,l
                rra
                ld a,h
                rra
                xor l
                ld l,a
                xor h
                ld h,a
                ld (seed),hl
                ld a,l
                ret

respawn_ix:     ; IX = an enemy: a new one at the top, a random column
                push hl
                call rnd
                and 31
                ld (ix+0),a
                ld (ix+1),FIELD_TOP
                ld (ix+2),ENEMY_HP
                pop hl
                ret

move_ship:      ; every other frame one column towards the lowest enemy
                ld a,(frames)
                and 1
                ret nz
                ld ix,enemies
                ld b,NUM_ENEMIES
                ld c,0                      ; the lowest row so far
                ld e,16                     ; its column
.find:          ld a,(ix+1)
                cp c
                jr c,.higher
                ld c,a
                ld e,(ix+0)
.higher:        push de
                ld de,OBJ_SIZE
                add ix,de
                pop de
                djnz .find
                ld a,(ship_x)
                cp e
                ret z
                jr c,.right
                dec a
                jr .moved
.right:         inc a
.moved:         ld (ship_x),a
                ret

fire:           ; a new bullet every fourth frame when none is flying
                ld a,(bullet_y)
                or a
                ret nz
                ld a,(frames)
                and 3
                ret nz
                ld a,(ship_x)
                ld (bullet_x),a
                ld a,FIELD_BOTTOM
                ld (bullet_y),a
                ret

move_bullet:    ld a,(bullet_y)
                or a
                ret z                       ; no bullet
                dec a
                cp FIELD_TOP
                jr nc,.flying
                xor a                       ; off the field
                ld (bullet_y),a
                ret
.flying:        ld (bullet_y),a
                ; on to the hit test

hit_test:       ; the bullet against the convoy and the bonus (the bonus can be shot too)
                ld ix,enemies
                ld b,NUM_ENEMIES + 1
.next:          ld a,(bullet_x)
                cp (ix+0)
                jr nz,.miss
                ld a,(bullet_y)
                cp (ix+1)
                jr nz,.miss
                xor a
                ld (bullet_y),a             ; the bullet is spent
                dec (ix+2)                  ; one hit point less
                ret nz
                ld hl,(score)               ; destroyed: 10 points, a new enemy at the top
                ld de,10
                add hl,de
                ld (score),hl
                jp respawn_ix
.miss:          ld de,OBJ_SIZE
                add ix,de
                djnz .next
                ret

move_enemies:   ; each enemy one row down every 8 frames, the convoy staggered
                ld ix,enemies
                ld b,NUM_ENEMIES
                ld c,0                      ; the enemy's stagger
.next:          ld a,(frames)
                add a,c
                and 7
                jr nz,.stay
                inc (ix+1)
                ld a,(ix+1)
                cp FIELD_BOTTOM
                jr c,.stay
                jr nz,.gone                 ; below the field
                ld a,(ship_x)
                cp (ix+0)
                jr nz,.stay
                ld hl,lives                 ; it rams the ship
                dec (hl)
                ld a,8
                ld (flash),a
.gone:          call respawn_ix
.stay:          ld de,OBJ_SIZE
                add ix,de
                inc c
                inc c
                inc c
                djnz .next
                ret

move_bonus:     ld hl,(bonus_timer)
                dec hl
                ld (bonus_timer),hl
                ld a,h
                or l
                jr nz,.fall
                ld hl,BONUS_EVERY           ; a new bonus at the top
                ld (bonus_timer),hl
                call rnd
                and 31
                ld (bonus_x),a
                ld a,FIELD_TOP
                ld (bonus_y),a
                ret
.fall:          ld a,(bonus_y)
                or a
                ret z                       ; none falling
                ld a,(frames)
                and 15
                ret nz
                ld a,(bonus_y)
                inc a
                cp FIELD_BOTTOM
                jr c,.down
                jr nz,.lost
                ld a,(ship_x)               ; on the bottom row: picked up if the ship is there
                ld hl,bonus_x
                cp (hl)
                ld a,FIELD_BOTTOM
                jr nz,.down
                ld hl,(score)
                ld de,50
                add hl,de
                ld (score),hl
.lost:          xor a
.down:          ld (bonus_y),a
                ret

check_lives:    ; out of lives: the demo goes on with new ones
                ld a,(lives)
                or a
                ret nz
                ld a,START_LIVES
                ld (lives),a
                ret

; --- the screen ---------------------------------------------------------------------------------------------------

scroll_terrain: ld hl,map_sub
                dec (hl)
                ret nz
                ld (hl),SCROLL_EVERY
                ld hl,(map_pos)
                inc hl
                ld de,MAP_ROWS
                or a
                sbc hl,de
                add hl,de
                jr c,.inside
                ld hl,0
.inside:        ld (map_pos),hl
                ret

draw_field:     ld hl,(map_pos)             ; the terrain row
                add hl,hl
                add hl,hl
                add hl,hl
                add hl,hl
                add hl,hl
                ld de,map
                add hl,de
                ld de,ATTR + TERRAIN_ROW * 32
                ld bc,32
                ldir
                ld hl,ATTR + FIELD_TOP * 32 ; the field cleared
                ld de,ATTR + FIELD_TOP * 32 + 1
                ld bc,(FIELD_BOTTOM - FIELD_TOP + 1) * 32 - 1
                ld (hl),FIELD_ATTR
                ldir
                ld ix,enemies
                ld b,NUM_ENEMIES
.enemy:         ld e,(ix+0)
                ld d,(ix+1)
                ld a,ENEMY_ATTR
                call plot
                ld de,OBJ_SIZE
                add ix,de
                djnz .enemy
                ld a,(bonus_y)
                or a
                jr z,.nobonus
                ld d,a
                ld a,(bonus_x)
                ld e,a
                ld a,BONUS_ATTR
                call plot
.nobonus:       ld a,(bullet_y)
                or a
                jr z,.nobullet
                ld d,a
                ld a,(bullet_x)
                ld e,a
                ld a,BULLET_ATTR
                call plot
.nobullet:      ld a,(ship_x)
                ld e,a
                ld d,FIELD_BOTTOM
                ld a,SHIP_ATTR
                call plot
                ld hl,flash                 ; the border red for a few frames after a ram
                ld a,(hl)
                or a
                jr z,.border
                dec (hl)
                ld a,2
.border:        out ($FE),a
                ret

plot:           ; A = attribute, D = row, E = column
                push af
                ld a,d
                rrca
                rrca
                rrca
                ld l,a
                and 3
                or high ATTR
                ld h,a
                ld a,l
                and $E0
                or e
                ld l,a
                pop af
                ld (hl),a
                ret

draw_status:    ld a,(lives)                ; one digit: at most 9
                cp 10
                jr c,.digit
                ld a,9
.digit:         ld (lives),a
                add a,'0'
                ld (status_txt+18),a
                ld hl,(score)
                ld de,status_txt+6
                call put_dec4
                ld hl,status_txt
                ld c,19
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

status_txt:     db "SCORE 0000  LIVES 0"

                align 256
map:            ; the terrain: dark ground with rocks of a few colours, generated
m_seed = $1D2B
                dup MAP_ROWS * 32
m_seed = ((m_seed >> 1) ^ (-(m_seed & 1) & $B400)) & $FFFF
                db (((m_seed >> 4) & 3) == 0) & ((m_seed & 7) << 3) | $01
                edup

score:          dw 0
frames:         dw 0
seed:           dw $ACE1
map_pos:        dw 0
map_sub:        db SCROLL_EVERY
bonus_timer:    dw BONUS_FIRST
flash:          db 0
ship_x:         db 16
bullet_x:       db 0
bullet_y:       db 0
enemies:        ds NUM_ENEMIES * OBJ_SIZE
bonus_x:        db 0
bonus_y:        db 0
lives:          db START_LIVES

end_of_program:
                assert end_of_program < $FC00
