; Source-level debug info fixture (unreal-asm tests/debuginfo): sjasmplus 1.23.1
;   sjasmplus --fullpath=off --sld=main.sld --lst=main.lst main.asm
    DEVICE ZXSPECTRUM128
    SLDOPT COMMENT break, log
    ORG #8000
    INCLUDE "inc.asm"
main:
    di
    border 2        ; log "border"
    call helper     ; break
.loop:
    jr .loop
table: db 1,2,3,4,5,6,7,8,9
    SLOT 3
    PAGE 1
    ORG #C000
inpage1:
    nop
    ret
    PAGE 3
    ORG #C000
inpage3:
    ld hl,table : ld (hl),a
    ret
