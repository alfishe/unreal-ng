; moonplay - a VGM player for a MoonSound (YMF278B, OPL4) in an ISA slot of the Peters Plus Sprinter.
;
; Assembler: sjasmplus (1.20+), built by moonbuild.py, which adds the 22-byte DSS EXE header.
;
; Command line: MOONPLAY.EXE <file.vgm>. Any key stops the music.
; The card is looked for in slot 1, then in slot 2, at its usual ports: the wavetable at #380, FM at #388.
; On a PicoGUS with the MoonSound firmware the wave ROM has to be loaded first: YRW801.ROM (2 MB) beside this
; program or in the current folder. It is loaded once and stays until the power goes off. The first 16 KB go
; last, so a ROM whose loading was broken off is not taken for a good one.
;
; The file is read into memory whole, so the disk does not disturb the music. Time comes from the chip's own timer 1:
; 32 steps of 80.8 us are exactly 114 samples of 44100 Hz. Commands of other chips are skipped.
;
; While the card is in window 3 the interrupts are off: it is let go every 32 commands and while the player waits.

	DEVICE NONE

DSS_OPEN	EQU #11
DSS_CLOSE	EQU #12
DSS_READ	EQU #13
DSS_SEEK	EQU #15
DSS_SCANKEY	EQU #31
DSS_GETMEM	EQU #3D
DSS_FREEMEM	EQU #3E
DSS_EXIT	EQU #41
DSS_APPINFO	EQU #47
DSS_PUTCHAR	EQU #5B
DSS_PCHARS	EQU #5C
BIOS_PAGES	EQU #C5		; A = block, HL = buffer: the block's pages, B = count

PORT_1FFD	EQU #1FFD
PORT_ISA	EQU #9FBD	; ISA latch: bits 5-0 = A19-A14, bit 6 = AEN, bit 7 = RESET
PORT_PAGE1	EQU #A2		; window 1 (#4000-#7FFF) page
PORT_PAGE3	EQU #E2		; window 3 (#C000-#FFFF) page

WAVE_ADDR	EQU #C380
WAVE_DATA	EQU #C381
FM_ADDR0	EQU #C388	; a read is the status
FM_DATA		EQU #C389
FM_ADDR1	EQU #C38A
PG_SELECT	EQU #C1D0	; PicoGUS configuration: unlock #CC, register number
PG_DATA		EQU #C1D2

TICK		EQU 114		; samples in 32 steps of timer 1
MAX_PAGES	EQU 128		; the longest file: 2 MB
NO_FILE		EQU #FF

	ORG #8100

Start:
	LD SP,StackTop
	LD A,NO_FILE
	LD (File),A
	IN A,(PORT_PAGE1)
	LD (OldPage1),A
	CALL TakeName
	LD HL,MsgBanner
	CALL Print
	LD A,(Name)
	OR A
	LD HL,MsgUsage
	JP Z,Fail

	CALL FindCard
	LD HL,MsgNoCard
	JP C,Fail
	LD HL,MsgFound
	CALL Print
	LD A,(PicoGus)
	OR A
	CALL NZ,NeedRom

	CALL LoadFile
	CALL CheckHeader
	LD HL,MsgPlay
	CALL Print
	CALL ChipInit
	CALL Play
	CALL ChipOff
	LD HL,MsgBye
	CALL Print
	LD B,0
	JR Exit

; HL = the message; never returns
Fail:
	CALL Print
	LD B,1
Exit:
	LD A,B
	LD (ExitCode),A
	LD A,(File)
	CP NO_FILE
	LD C,DSS_CLOSE
	CALL NZ,Dss
	LD A,(OldPage1)
	LD (Page1),A
	OUT (PORT_PAGE1),A
	LD A,(HaveBlock)
	OR A
	JR Z,.noBlock
	LD A,(Block)
	LD C,DSS_FREEMEM
	RST #10
.noBlock:
	LD A,(ExitCode)
	LD B,A
	LD C,DSS_EXIT
	RST #10

Print:
	LD C,DSS_PCHARS
; A DSS call. It may leave another page in window 1
Dss:
	RST #10
	PUSH AF
	LD A,(Page1)
	OUT (PORT_PAGE1),A
	POP AF
	RET

; The file name: the command line without the spaces around it
TakeName:
	LD A,(OldPage1)
	LD (Page1),A
	LD B,(IX+0)
	PUSH IX
	POP HL
	LD DE,Name
	INC B
	JR .next
.byte:
	INC HL
	LD A,(HL)
	CP ' '+1
	JR NC,.keep
	LD A,E			; a space: skipped before the name, the end after it
	CP low Name
	JR Z,.next
	JR .end
.keep:
	LD (DE),A
	INC DE
.next:
	DJNZ .byte
.end:
	XOR A
	LD (DE),A
	RET

;-------------------------------------------------------------- the card

; Window 3 = the slot's ISA I/O space, interrupts off. Keeps HL, DE
IsaOpen:
	DI
	IN A,(PORT_PAGE3)
	LD (OldPage3),A
	LD BC,PORT_1FFD
	LD A,#11
	OUT (C),A
	LD A,(IsaPage)
	OUT (PORT_PAGE3),A
	LD BC,PORT_ISA
	XOR A
	OUT (C),A
	RET

; AEN on, window 3 back, interrupts on. Keeps HL, DE, AF
IsaClose:
	PUSH AF
	LD BC,PORT_ISA
	LD A,#40
	OUT (C),A
	LD A,(OldPage3)
	OUT (PORT_PAGE3),A
	LD BC,PORT_1FFD
	LD A,#01
	OUT (C),A
	POP AF
	EI
	RET

; CF = 1: no card in either slot
FindCard:
	LD A,#D4
	CALL .slot
	RET NC
	LD HL,MsgSlotNum
	INC (HL)
	LD A,#D6
.slot:
	LD (IsaPage),A
	CALL IsaOpen
	LD A,5			; NEW and NEW2: the wavetable answers
	LD (FM_ADDR1),A
	CALL Settle
	LD A,3
	LD (FM_DATA),A
	CALL Settle
	LD A,2
	LD (WAVE_ADDR),A
	CALL Settle
	LD A,(WAVE_DATA)
	AND #E0
	CP #20			; the YMF278B's number
	SCF
	JP NZ,IsaClose
	LD A,#CC		; a PicoGUS?
	LD (PG_SELECT),A
	XOR A
	LD (PG_SELECT),A
	LD A,(PG_DATA)
	CP #DD
	JR NZ,.found
	LD A,3
	LD (PG_SELECT),A
	LD A,(PG_DATA)
	CP 8			; its MoonSound firmware
	JR NZ,.found
	LD (PicoGus),A
.found:
	OR A
	JP IsaClose

; The chip takes a register write in 1.7 us, an OPL4 on a card of its own does not hold the bus meanwhile
Settle:
	PUSH BC
	LD B,4
	DJNZ $
	POP BC
	RET

; Register D of the wavetable <- E. The card is open
WaveOut:
	LD A,D
	LD (WAVE_ADDR),A
	CALL Settle
	LD A,E
	LD (WAVE_DATA),A
	JR Settle

; FM register D of bank C (0, 1) <- E. The card is open
FmOut:
	LD A,D
	BIT 0,C
	JR NZ,.bank1
	LD (FM_ADDR0),A
	JR .data
.bank1:
	LD (FM_ADDR1),A
.data:
	CALL Settle
	LD A,E
	LD (FM_DATA),A
	JR Settle

; The address of the wave memory: BHL. The card is open, the memory open to the host
WaveAddress:
	LD D,3
	LD E,B
	CALL WaveOut
	INC D
	LD E,H
	CALL WaveOut
	INC D
	LD E,L
	CALL WaveOut
	LD A,6
	LD (WAVE_ADDR),A
	JR Settle

; Everything silent, NEW and NEW2 on, the timer running
ChipInit:
	CALL ChipOff
	CALL IsaOpen
	LD C,1
	LD DE,#0503
	CALL FmOut
	LD DE,#0210		; the wavetable: no access from the host
	CALL WaveOut
	LD DE,#F81B
	CALL WaveOut
	LD DE,#F900
	CALL WaveOut
	LD C,0
	LD DE,#02E0		; timer 1: 32 steps
	CALL FmOut
	LD DE,#0480
	CALL FmOut
	LD DE,#0421
	CALL FmOut
	JP IsaClose

; Every voice off; FM as an OPL2 finds it
ChipOff:
	CALL IsaOpen
	LD C,1
	LD DE,#0503
	CALL FmOut
	LD DE,#6840		; 24 wavetable voices: key off, damped
.wave:
	CALL WaveOut
	INC D
	LD A,D
	CP #80
	JR NZ,.wave
	CALL IsaClose
	LD C,1
	CALL .fm
	LD C,0
.fm:
	PUSH BC
	CALL IsaOpen
	POP BC
	LD E,0
	LD D,#B0
.key:
	CALL FmOut
	INC D
	LD A,D
	CP #B9
	JR NZ,.key
	LD DE,#BD00
	CALL FmOut
	LD DE,#403F
.level:
	CALL FmOut
	INC D
	LD A,D
	CP #56
	JR NZ,.level
	LD DE,#0480
	BIT 0,C
	CALL Z,FmOut
	LD DE,#0400		; bank 1: no four-operator voices
	BIT 0,C
	CALL NZ,FmOut
	PUSH BC
	CALL IsaClose
	POP BC
	RET

;-------------------------------------------------------------- the wave ROM of a PicoGUS

NeedRom:
	LD HL,MsgPico
	CALL Print
	CALL OpenRom
	JR NC,.opened
	LD HL,MsgNoRom		; it may be there already: the music plays, perhaps without the wavetable
	JP Print
.opened:
	LD B,1
	CALL GetPages
	LD A,(Pages)
	CALL SetPage1
	CALL ReadPage		; the first 16 KB: what the card has?
	LD HL,MsgBadRom
	JP C,Fail
	CALL RomIsThere
	JR NZ,.load
	LD HL,MsgRomThere
	CALL Print
	JR .close
.load:
	LD HL,MsgLoading
	CALL Print
	LD A,1
	LD (RomPage),A
	LD A,1
	CALL RomGate
.page:
	CALL ReadPage
	LD HL,MsgBadRom
	JR C,.failed
	CALL SendPage
	LD A,(RomPage)
	INC A
	LD (RomPage),A
	AND 7
	LD A,'.'
	LD C,DSS_PUTCHAR
	CALL Z,Dss
	LD A,(RomPage)
	CP 128
	JR NZ,.page
	CALL CloseFile		; the first 16 KB close the work
	CALL OpenRom
	LD HL,MsgBadRom
	JR C,.failed
	CALL ReadPage
	LD HL,MsgBadRom
	JR C,.failed
	XOR A
	LD (RomPage),A
	CALL SendPage
	XOR A
	CALL RomGate
	CALL RomIsThere
	LD HL,MsgCheck
	JP NZ,Fail
	LD HL,MsgDone
	CALL Print
.close:
	CALL CloseFile
	JP FreePages
.failed:
	PUSH HL
	XOR A
	CALL RomGate
	POP HL
	JP Fail

; The ROM beside the program, else in the current folder. CF = 1: neither
OpenRom:
	LD HL,RomPath
	LD BC,#0100+DSS_APPINFO	; the program's folder, with a '\' at its end
	CALL Dss
	LD HL,RomPath
	JR C,.here
.end:
	LD A,(HL)
	INC HL
	OR A
	JR NZ,.end
	DEC HL
	EX DE,HL
	LD HL,RomName
	LD BC,RomNameEnd-RomName
	LDIR
	LD HL,RomPath
	CALL OpenFile
	RET NC
.here:
	LD HL,RomName
OpenFile:
	LD A,1
	LD C,DSS_OPEN
	CALL Dss
	RET C
	LD (File),A
	RET

CloseFile:
	LD A,(File)
	LD C,DSS_CLOSE
	CALL Dss
	LD A,NO_FILE
	LD (File),A
	RET

; Register #23 of the PicoGUS <- A: 1 opens the ROM part of the wave memory
RomGate:
	LD E,A
	CALL IsaOpen
	LD A,#CC
	LD (PG_SELECT),A
	LD A,#23
	LD (PG_SELECT),A
	LD A,E
	LD (PG_DATA),A
	JP IsaClose

; ZF = 1: the card's memory starts like the page in window 1 (512 bytes are compared)
RomIsThere:
	CALL IsaOpen
	LD DE,#0211
	CALL WaveOut
	LD B,0
	LD HL,0
	CALL WaveAddress
	LD HL,#4000
	LD DE,WAVE_DATA
.byte:
	LD A,(DE)
	CP (HL)
	JR NZ,.end
	INC HL
	BIT 1,H
	JR Z,.byte
	XOR A
.end:
	PUSH AF
	LD DE,#0210
	CALL WaveOut
	POP AF
	JP IsaClose

; 16 KB from window 1 to the page RomPage of the wave memory, 256 bytes at a time
SendPage:
	LD HL,#4000
.block:
	PUSH HL
	CALL IsaOpen
	LD DE,#0211
	CALL WaveOut
	POP HL
	PUSH HL
	LD A,(RomPage)		; address = page * 16384 + offset
	LD B,A
	XOR A
	SRL B
	RRA
	SRL B
	RRA
	RES 6,H
	OR H
	LD H,A
	CALL WaveAddress
	POP HL
	LD DE,WAVE_DATA
.byte:
	DUP 8
	LD A,(HL)
	LD (DE),A
	INC L
	EDUP
	JR NZ,.byte
	LD DE,#0210
	CALL WaveOut
	CALL IsaClose
	INC H
	BIT 7,H
	JR Z,.block
	RET

;-------------------------------------------------------------- memory and the file

; B = how many pages of 16 KB; their numbers to Pages. Ends the program if there is no such memory
GetPages:
	LD C,DSS_GETMEM
	CALL Dss
	LD HL,MsgMemory
	JP C,Fail
	LD (Block),A
	LD HL,HaveBlock
	LD (HL),1
	LD HL,Pages
	LD C,BIOS_PAGES
	RST #08
	PUSH AF
	LD A,(Page1)
	OUT (PORT_PAGE1),A
	POP AF
	LD HL,MsgMemory
	JP C,Fail
	RET

FreePages:
	LD A,(OldPage1)
	CALL SetPage1
	XOR A
	LD (HaveBlock),A
	LD A,(Block)
	LD C,DSS_FREEMEM
	JP Dss

SetPage1:
	LD (Page1),A
	OUT (PORT_PAGE1),A
	RET

; Window 1 <- the next 16 KB of the file. DE = how many came; CF = 1: fewer than 16 KB, or an error
ReadPage:
	LD HL,#4000
.more:
	LD (ReadAt),HL
	EX DE,HL
	LD HL,#8000
	OR A
	SBC HL,DE
	EX DE,HL		; DE = what is missing
	LD A,(File)
	LD C,DSS_READ
	CALL Dss
	JR C,.end
	LD HL,(ReadAt)
	ADD HL,DE
	LD (ReadAt),HL
	BIT 7,H
	JR NZ,.full
	LD A,D
	OR E
	JR NZ,.more
.end:
	LD HL,(ReadAt)
	LD DE,-#4000
	ADD HL,DE
	EX DE,HL
	SCF
	RET
.full:
	LD DE,#4000
	OR A
	RET

; The whole file into memory
LoadFile:
	LD HL,Name
	CALL OpenFile
	LD HL,MsgNoFile
	JP C,Fail
	LD HL,0			; the length: the pointer to the end
	LD IX,0
	LD A,(File)
	LD BC,#0200+DSS_SEEK
	CALL Dss
	LD DE,MsgNoFile
	JR C,.fail
	LD DE,MsgBig		; HL:IX = the length
	LD A,H
	OR A
	JR NZ,.fail
	LD A,L
	CP #20
	JR NC,.fail
	PUSH IX			; pages = length / 16384 + 1
	POP DE
	LD A,D
	RLCA
	RLCA
	AND 3
	LD B,A
	LD A,L
	ADD A,A
	ADD A,A
	OR B
	INC A
	LD (PageCount),A
	LD HL,0
	LD IX,0
	LD A,(File)
	LD BC,DSS_SEEK		; B = 0: from the start
	CALL Dss
	LD A,(PageCount)
	LD B,A
	CALL GetPages
	LD HL,Pages
.page:
	LD (PageAt),HL
	LD A,(HL)
	CALL SetPage1
	CALL ReadPage
	JR C,.last
	LD HL,(PageAt)
	INC HL
	LD A,(PageCount)
	ADD A,low Pages		; Pages does not cross a 256-byte border
	CP L
	JR NZ,.page
	JP CloseFile
.last:
	LD HL,#4000		; an end mark after the data: command #66
	ADD HL,DE
	LD (HL),#66
	JP CloseFile
.fail:
	EX DE,HL
	JP Fail

; A VGM for this chip? Sets DataAt and LoopAt, offsets in the file
CheckHeader:
	LD A,(Pages)
	CALL SetPage1
	LD HL,(#4000)
	LD DE,#8B1F
	OR A
	SBC HL,DE
	LD HL,MsgPacked
	JP Z,Fail
	LD HL,(#4000)
	LD DE,#6756		; "Vg"
	OR A
	SBC HL,DE
	JR NZ,.bad
	LD HL,(#4002)
	LD DE,#206D		; "m "
	OR A
	SBC HL,DE
.bad:
	LD HL,MsgBadFile
	JP NZ,Fail
	LD HL,(#4034)		; from here to the data; 0 before version 1.50
	LD A,(#4036)
	LD DE,#34
	LD C,A
	OR H
	OR L
	JR NZ,.offset
	LD HL,#0C
.offset:
	CALL .store
	LD (DataAt),HL
	LD (DataAt+2),A
	LD HL,(#401C)
	LD A,(#401E)
	LD C,A
	OR H
	OR L
	LD (HasLoop),A
	LD DE,#1C
	CALL .store
	LD (LoopAt),HL
	LD (LoopAt+2),A
	LD HL,(DataAt)		; a clock for the YMF278B, if the header reaches it
	LD DE,#64
	OR A
	SBC HL,DE
	LD HL,MsgOther
	JP C,Print
	LD HL,(#4060)
	LD A,H
	OR L
	RET NZ
	LD HL,MsgOther
	JP Print
.store:
	ADD HL,DE
	LD A,C
	ADC A,0
	RET

;-------------------------------------------------------------- the player

; The reading position <- the offset AHL in the file
SeekFile:
	LD B,A
	LD A,H
	RLCA
	RLCA
	AND 3
	LD C,A
	LD A,B
	ADD A,A
	ADD A,A
	OR C
	LD (PageNum),A
	RES 7,H
	SET 6,H
ShowPage:			; page PageNum into window 1; keeps HL, DE
	PUSH HL
	LD A,(PageNum)
	LD L,A
	LD H,0
	LD BC,Pages
	ADD HL,BC
	LD A,(HL)
	CALL SetPage1
	POP HL
	RET

; A = the next byte of the file, HL = the reading position
Next:
	LD A,(HL)
	INC L
	RET NZ
	INC H
	BIT 7,H
	RET Z
	PUSH AF
	PUSH BC
	LD H,#40
	LD A,(PageNum)
	INC A
	LD (PageNum),A
	CALL ShowPage
	POP BC
	POP AF
	RET

Play:
	LD HL,0
	LD (Credit),HL
	LD HL,(DataAt)
	LD A,(DataAt+2)
	CALL SeekFile
	CALL IsaOpen
	LD A,32
	LD (Burst),A
.loop:
	LD A,(Burst)
	DEC A
	LD (Burst),A
	CALL Z,Breath
	CALL Next
	CP #D0			; the commands of this chip first
	JR Z,.opl4
	CP #5E
	JR Z,.fm0
	CP #5F
	JR Z,.fm1
	CP #5A
	JR Z,.fm0
	CP #70
	JR C,.below70
	CP #90
	JR C,.short
	JP .skip
.below70:
	CP #61
	JR Z,.wait
	CP #62
	LD DE,735
	JR Z,.waitDe
	CP #63
	LD DE,882
	JR Z,.waitDe
	CP #66
	JR Z,.end
	CP #67
	JP Z,Block67
	JP .skip

.opl4:
	CALL Next
	AND #7F
	CP 2
	JR Z,.wave
	JR NC,.drop2
	LD C,A
	JR .fm
.fm1:
	LD C,1
	JR .fm
.fm0:
	LD C,0
.fm:
	CALL Next
	LD D,A
	CALL Next
	LD E,A
	BIT 0,C
	JR NZ,.send
	LD A,D			; the timers are the player's
	SUB 2
	CP 3
	JR C,.loop
.send:
	CALL FmOut
	JR .loop
.wave:
	CALL Next
	LD D,A
	CALL Next
	LD E,A
	CALL WaveOut
	JR .loop
.drop2:
	CALL Next
	CALL Next
	JP .loop

.short:				; #70-#7F: 1 to 16 samples; #80-#8F: a YM2612 sample and 0 to 15
	BIT 7,A
	JR NZ,.dac
	INC A
.dac:
	AND #1F
	LD E,A
	LD D,0
	JR .waitDe
.wait:
	CALL Next
	LD E,A
	CALL Next
	LD D,A
.waitDe:
	CALL Wait
	JP NC,.loop
.stop:
	JP IsaClose
.end:
	LD A,(HasLoop)
	OR A
	JR Z,.stop
	LD HL,(LoopAt)
	LD A,(LoopAt+2)
	CALL SeekFile
	CALL Breath
	LD A,(Key)
	OR A
	JR NZ,.stop
	JP .loop

; A command of another chip: its length from its upper half
.skip:
	LD C,A
	LD B,0
	CP #90
	JR C,.byRange
	CP #96
	JR NC,.byRange
	SUB #90
	LD E,A
	LD D,0
	PUSH HL
	LD HL,StreamLength
	ADD HL,DE
	LD B,(HL)
	POP HL
	JR .drop
.byRange:
	LD A,C
	RRCA
	RRCA
	RRCA
	RRCA
	AND #0F
	LD E,A
	LD D,0
	PUSH HL
	LD HL,RangeLength
	ADD HL,DE
	LD B,(HL)
	POP HL
	LD A,C			; #4F and #50 have one byte
	CP #4F
	JR Z,.one
	CP #50
	JR NZ,.drop
.one:
	LD B,1
.drop:
	INC B
	DEC B
	JP Z,.loop
.dropByte:
	CALL Next
	DJNZ .dropByte
	JP .loop

StreamLength:
	DB 4,4,5,10,1,4
RangeLength:			; by the upper half of the command; 0: has none
	DB 0,0,0,1,2,2,0,0,0,0,2,2,3,3,4,4

; #67 #66 type length:4 - a block of data. The samples for the chip's RAM (type #87) go to the card
Block67:
	CALL Next
	CALL Next
	LD C,A
	CALL Next
	LD E,A
	CALL Next
	LD D,A
	CALL Next
	LD B,A
	CALL Next		; (the top byte: nothing is so long)
	LD A,C
	LD (BlockLeft),DE
	PUSH HL
	LD HL,BlockLeft+2
	LD (HL),B
	POP HL
	CP #87
	JR Z,.samples
.skip:
	CALL .more
	JP Z,Play.loop
	CALL Next
	JR .skip
.samples:
	LD B,4			; the size of the whole memory
.size:
	CALL Next
	CALL .more
	DJNZ .size
	CALL Next		; where these go: from the start of the RAM
	LD E,A
	CALL .more
	CALL Next
	LD D,A
	CALL .more
	CALL Next
	OR #20
	LD B,A
	CALL .more
	CALL Next
	CALL .more
	PUSH HL
	EX DE,HL
	LD DE,#0211
	CALL WaveOut
	CALL WaveAddress
	POP HL
	LD E,0
.byte:
	CALL .more
	JR Z,.done
	CALL Next
	LD (WAVE_DATA),A
	INC E
	JR NZ,.byte
	CALL Breath
	JR .byte
.done:
	LD DE,#0210
	CALL WaveOut
	JP Play.loop
; BlockLeft - 1; ZF = 1: it was 0 already. Keeps HL, DE, BC
.more:
	PUSH HL
	PUSH DE
	LD HL,(BlockLeft)
	LD A,(BlockLeft+2)
	LD E,A
	OR H
	OR L
	JR Z,.none
	LD A,H
	OR L
	JR NZ,.low
	DEC E
.low:
	DEC HL
	LD (BlockLeft),HL
	LD A,E
	LD (BlockLeft+2),A
	OR 1
.none:
	POP DE
	POP HL
	RET

; DE samples to wait. CF = 1: a key was pressed
Wait:
	BIT 7,D			; the credit has 15 bits
	JR Z,.one
	PUSH DE
	LD DE,#7000
	CALL .one
	POP DE
	RET C
	LD A,D
	SUB #70
	LD D,A
	JR Wait
.one:
	PUSH HL
	LD HL,(Credit)
	OR A
	SBC HL,DE
	LD (Credit),HL
	JR C,.short		; the credit was less than the wait: it is negative now
	POP HL
	OR A
	RET
.short:
	CALL Breath
	LD A,(Key)
	OR A
	JR NZ,.key
	LD HL,(Credit)
	BIT 7,H
	JR NZ,.short
	POP HL
	OR A
	RET
.key:
	POP HL
	SCF
	RET

; Lets the interrupts in, looks at the timer and, every 8th tick of it, at the keyboard. Keeps HL, DE, BC
Breath:
	PUSH HL
	PUSH DE
	PUSH BC
	LD A,32
	LD (Burst),A
	CALL IsaClose
	CALL IsaOpen
	LD A,(FM_ADDR0)
	AND #40
	JR Z,.end
	LD C,0
	LD DE,#0480		; the flag off, the timer runs on
	CALL FmOut
	LD HL,(Credit)
	LD DE,TICK
	ADD HL,DE
	LD (Credit),HL
	LD HL,KeyTick
	DEC (HL)
	JR NZ,.end
	LD (HL),8
	CALL IsaClose
	LD C,DSS_SCANKEY	; ZF = 1: no key
	CALL DssKey
	CALL IsaOpen
.end:
	POP BC
	POP DE
	POP HL
	RET
DssKey:
	RST #10
	LD A,0
	JR Z,.none
	INC A
.none:
	LD (Key),A
	LD A,(Page1)
	OUT (PORT_PAGE1),A
	RET

MsgBanner:
	DB "moonplay - VGM player for a MoonSound (OPL4) in an ISA slot",13,10,0
MsgUsage:
	DB "Usage: MOONPLAY file.vgm",13,10,0
MsgNoCard:
	DB "No MoonSound in the ISA slots (ports #380 and #388).",13,10,0
MsgFound:
	DB "MoonSound found in ISA slot "
MsgSlotNum:
	DB "1",13,10,0
MsgPico:
	DB "PicoGUS: ",0
MsgNoRom:
	DB "YRW801.ROM not found, the wavetable may be silent.",13,10,0
MsgRomThere:
	DB "the wave ROM is loaded.",13,10,0
MsgLoading:
	DB "loading YRW801.ROM ",0
MsgDone:
	DB " done",13,10,0
MsgBadRom:
	DB 13,10,"YRW801.ROM cannot be read to its end (2 MB).",13,10,0
MsgCheck:
	DB 13,10,"The card did not keep the wave ROM.",13,10,0
MsgMemory:
	DB "Not enough memory.",13,10,0
MsgNoFile:
	DB "The file cannot be opened.",13,10,0
MsgBig:
	DB "The file is longer than 2 MB.",13,10,0
MsgPacked:
	DB "The file is packed (VGZ). Unpack it first.",13,10,0
MsgBadFile:
	DB "Not a VGM file.",13,10,0
MsgOther:
	DB "The file is not for an OPL4: only its OPL2 and OPL3 parts will sound.",13,10,0
MsgPlay:
	DB "Playing. Any key stops.",13,10,0
MsgBye:
	DB "Stopped.",13,10,0
RomName:
	DB "YRW801.ROM",0
RomNameEnd:

IsaPage:	DB #D4
PicoGus:	DB 0
OldPage1:	DB 0
OldPage3:	DB 0
Page1:		DB 0
File:		DB NO_FILE
ExitCode:	DB 0
Block:		DB 0
HaveBlock:	DB 0
RomPage:	DB 0
ReadAt:		DW 0
PageCount:	DB 0
PageAt:		DW 0
PageNum:	DB 0
DataAt:		DS 3
LoopAt:		DS 3
HasLoop:	DB 0
Credit:		DW 0
Burst:		DB 0
KeyTick:	DB 8
Key:		DB 0
BlockLeft:	DS 3

	ALIGN 256
Pages:		DS 256		; BIOS may write more than was asked
Name:		DS 256
RomPath:	DS 256+16
	DS 512
StackTop:
CodeEnd:
	ASSERT CodeEnd <= #C000	; window 3 is the card
