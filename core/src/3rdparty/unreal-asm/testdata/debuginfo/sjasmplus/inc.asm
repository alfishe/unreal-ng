; Included by main.asm: a macro and a routine
    MACRO border c
        ld a,c
        out (254),a
    ENDM
helper:
    ret
