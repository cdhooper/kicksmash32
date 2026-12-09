; smashdiag.asm - Amiga 500 (68000) bring-up diagnostic ROM for KickSmash
;
; Every result is reported through the ROM fetch trace, so no working RAM,
; serial or display is needed. Build: make   Decode: ./smashdecode.py <prom log>
;
; KickSmash keeps the LAST ~1200 ROM fetches. This ROM therefore:
;   1. runs all tests, keeping results only in CPU registers (no RAM use)
;   2. prints the results on serial (9600 8N1) - the polling loops scroll
;      out of the trace window, which is fine
;   3. reports every result byte by jumping into slot <value> of a
;      256-slot table at RPT_BASE + n*$400 (slot = 4 bytes)
;   4. STOPs, so the trace ends with the report.
; If the CPU hangs on a bus access, the trace simply ends at the code that
; made the access; smashdecode.py names the routine using the vasm listing.
; Exceptions land in a per-vector stub at EXC_BASE + vector*8 (STOP loop).
;
; Result registers (see smashdecode.py for the full interpretation):
;   d2  [31:24] DENISEID low byte   [23:16] flags   [15:8] CIA-B data err
;       [7:0] CIA-A data err
;       flags: 0 CIA-A timer counts  1 CIA-A ICR TA set  2 CIA-B timer counts
;              3 CIA-B ICR TA set  4 beam counter moves  5 VERTB seen
;              6 OVL stuck (ROM still at $0)
;              7 CPU is 68020 or later: d7/a3 use the 32-bit layout below
;   d3  [31:16] VPOSR (Agnus ID)  [15:0] DMACON readback err bits
;   d4  [31:16] INTENA readback err bits  [15:0] blitter data err bits
;   d5  [31:16] chip RAM data bus: bits read 0 when written 1
;       [15:0]  chip RAM data bus: bits read 1 when written 0
;   d6  [20:0] address line fails (bit 0 = base word, bit n = A<n>)
;       [22:21] alias test $80000 vs $0 (A19), [31,23] same for $100000 (A20):
;              0 not run  1 no alias  2 alias (Agnus ignores that line)
;              3 inconclusive (too many bad data bits at $0)
;              The march covers only the decoded size (512K/1M/2M) and the
;              $180000 blitter test is skipped when A20 aliases.
;       24 UDS (even byte) lane fail  25 LDS (odd byte) lane fail
;       26 blit timeout @$1000  27 blit data err @$1000
;       28 blit timeout @$180000  29 blit data err @$180000
;       30 first march failure was in pass 2 (~address)
;   d7  march fail bits: [31:16] $000000-$07FFFF  [15:0] $080000-$0FFFFF
;   a3  march fail bits: [31:16] $100000-$17FFFF  [15:0] $180000-$1FFFFF
;       If d2 flag 7 (68020+, e.g. A3000 32-bit chip RAM), per 1 MB bank and
;       word half instead: d7 = $000000-$0FFFFF, a3 = $100000-$1FFFFF,
;       [31:16] word at addr+0 (A1=0), [15:0] word at addr+2 (A1=1)
;   a2  first march fail address ($FFFFFFFF = none)
;   usp first march fail XOR (read ^ expected)
;   a4  Paula serial (before RAM tests): [11:0] poll loops from 2nd TBE to
;       TSRE, [23:12] poll loops from 2nd SERDAT write to TBE (4095 = timeout)
;       [31:24] flags: 0 TSRE=1 idle  1 TBE=1 idle
;              2 TBE=1 within 50 polls of 1st write  3 TSRE=0 at that moment
;              4 TBE=0 right after 2nd write  5 TSRE=0 right after 2nd write
;              6 TBE timeout  7 TSRE timeout

        machine 68000

RPT_BASE equ    $f90000         ; report tables, $400 bytes each
EXC_BASE equ    $f88000         ; exception stubs, 8 bytes per vector
RAMTOP  equ     $200000         ; 2 MB chip RAM

; Custom chips
DMACONR equ     $dff002
VPOSR   equ     $dff004
VHPOSR  equ     $dff006
SERDATR equ     $dff018
INTENAR equ     $dff01c
INTREQR equ     $dff01e
SERDAT  equ     $dff030
SERPER  equ     $dff032
BLTCON0 equ     $dff040
BLTCON1 equ     $dff042
BLTAFWM equ     $dff044
BLTALWM equ     $dff046
BLTDPT  equ     $dff054
BLTSIZE equ     $dff058
BLTDMOD equ     $dff066
BLTADAT equ     $dff074
DENISEID equ    $dff07c
DMACON  equ     $dff096
INTENA  equ     $dff09a
INTREQ  equ     $dff09c
ADKCON  equ     $dff09e
BPLCON0 equ     $dff100
BPLCON3 equ     $dff106
BPLCON4 equ     $dff10c
COLOR00 equ     $dff180

; Screen colour (COLOR00) per stage, for a quick look without the trace.
; Set once at the start of a stage, never inside an inner loop. A hang
; leaves the colour of the stage it happened in. See doc/smashdiag.md.
COL_START equ   $606            ; display set up (quiet_custom)
COL_CIA   equ   $660            ; CIA tests
COL_CUST  equ   $066            ; Agnus / Denise / Paula registers
COL_SER   equ   $a50            ; Paula serial test
COL_RAM   equ   $555            ; OVL off, data bus, address, alias, lanes
COL_MW1   equ   $038            ; march pass 1 write
COL_MV1   equ   $05a            ; march pass 1 verify
COL_MW2   equ   $07c            ; march pass 2 write
COL_MV2   equ   $09e            ; march pass 2 verify
COL_BLIT  equ   $a0a            ; blitter tests
COL_SOUT  equ   $aaa            ; serial KSDIAG line
COL_PASS  equ   $0f0            ; report: every result as expected
COL_FAIL  equ   $f00            ; report: some test failed (see the trace)
COLOR   macro
        move.w  #\1,COLOR00
        endm

; CIAs (register offsets from PRA)
CIAA    equ     $bfe001
CIAB    equ     $bfd000
C_PRA   equ     $000
C_DDRA  equ     $200
C_TALO  equ     $400
C_TAHI  equ     $500
C_TBLO  equ     $600
C_TBHI  equ     $700
C_ICR   equ     $d00
C_CRA   equ     $e00
C_CRB   equ     $f00

        org     $f80000
rom_start:
        dc.w    $1114,$4ef9     ; SSP (unused) / Kickstart-style header
        dc.l    start           ; initial PC
v       set     2
        rept    254             ; vectors 2-255 -> per-vector stubs
        dc.l    EXC_BASE+v*8
v       set     v+1
        endr

; ---------------------------------------------------------------------
start:
        move.w  #$2700,sr
        lea     $1000.w,sp
        moveq   #0,d2
        moveq   #0,d3
        moveq   #0,d4
        moveq   #0,d5
        moveq   #0,d6
        moveq   #0,d7

; --- Phase 0: quiet the chipset (first custom chip + CIA writes) ---
quiet_custom:
        move.w  #$7fff,INTENA
        move.w  #$7fff,INTREQ
        move.w  #$7fff,INTREQ
        move.w  #$7fff,DMACON
        move.w  #$0200,BPLCON0          ; no bitplanes, colour burst on
        move.w  #$0c00,BPLCON3          ; AGA: palette bank 0 (as Kickstart)
        move.w  #$0011,BPLCON4          ; AGA: no bitplane XOR (as Kickstart)
        COLOR   COL_START
quiet_cia:
        move.b  #$7f,CIAA+C_ICR
        move.b  #$7f,CIAB+C_ICR
        move.b  #0,CIAA+C_CRA
        move.b  #0,CIAA+C_CRB
        move.b  #0,CIAB+C_CRA
        move.b  #0,CIAB+C_CRB

; --- Phase 1: CIAs ---
test_ciaa:
        COLOR   COL_CIA
        lea     CIAA,a0
        lea     .ra(pc),a5
        bra     cia_test
.ra     move.b  d0,d2                   ; CIA-A data err -> d2[7:0]
        move.b  d1,d5                   ; flags (temp in d5)
test_ciab:
        lea     CIAB,a0
        lea     .rb(pc),a5
        bra     cia_test
.rb     lsl.w   #8,d0
        or.w    d0,d2                   ; CIA-B data err -> d2[15:8]
        lsl.b   #2,d1
        or.b    d1,d5

; --- Phase 2: custom chips ---
test_agnus_id:
        COLOR   COL_CUST
        move.w  VPOSR,d3
        swap    d3
        clr.w   d3                      ; d3[31:16] = VPOSR
test_denise_id:
        moveq   #0,d0
        move.w  DENISEID,d0
        and.w   #$ff,d0
        ror.l   #8,d0
        or.l    d0,d2                   ; d2[31:24] = DENISEID low byte
test_beam:
        move.w  VHPOSR,d0
        move.w  #500,d1
.bd     dbra    d1,.bd
        cmp.w   VHPOSR,d0
        beq.s   .nb
        bset    #4,d5
.nb
test_vertb:
        move.w  #$7fff,INTREQ
        moveq   #-1,d1
.vb     btst    #5,INTREQR+1
        bne.s   .vbok
        dbra    d1,.vb
        bra.s   .vbx
.vbok   bset    #5,d5
.vbx
test_dmacon:                            ; Agnus register readback
        moveq   #10,d1
.dm     moveq   #0,d0
        bset    d1,d0
        move.w  #$7fff,DMACON
        move.w  d0,d4
        or.w    #$8000,d4
        move.w  d4,DMACON
        move.w  DMACONR,d4
        and.w   #$07ff,d4
        eor.w   d0,d4
        or.w    d4,d3
        dbra    d1,.dm
        move.w  #$85ff,DMACON           ; everything except DMAEN
        move.w  DMACONR,d4
        and.w   #$07ff,d4
        eor.w   #$05ff,d4
        or.w    d4,d3
        move.w  #$7fff,DMACON
        move.w  DMACONR,d4
        and.w   #$07ff,d4
        or.w    d4,d3
test_intena:                            ; Paula register readback
        moveq   #14,d1
.ie     moveq   #0,d0
        bset    d1,d0
        move.w  #$7fff,INTENA
        move.w  d0,d4
        or.w    #$8000,d4
        move.w  d4,INTENA
        move.w  INTENAR,d4
        and.w   #$7fff,d4
        eor.w   d0,d4
        or.w    d4,d6
        dbra    d1,.ie
        move.w  #$ffff,INTENA
        move.w  INTENAR,d4
        and.w   #$7fff,d4
        eor.w   #$7fff,d4
        or.w    d4,d6
        move.w  #$7fff,INTENA
        move.w  INTENAR,d4
        and.w   #$7fff,d4
        or.w    d4,d6
        move.w  d6,d4
        swap    d4
        clr.w   d4                      ; d4[31:16] = INTENA err
        moveq   #0,d6

; --- Phase 2b: Paula serial TBE/TSRE (two '*' at 9600) ---
test_serial:
        COLOR   COL_SER
        move.w  #$0800,ADKCON           ; UARTBRK off
        move.w  #368,d0                 ; PAL 9600
        btst    #28,d3                  ; VPOSR bit 12 = NTSC
        beq.s   .p
        move.w  #371,d0                 ; NTSC 9600
.p      move.w  d0,SERPER
        moveq   #0,d6
        moveq   #-1,d1                  ; wait for idle (TSRE)
.i      btst    #4,SERDATR
        bne.s   .id
        dbra    d1,.i
.id     move.b  SERDATR,d0              ; SERDATR[15:8]: TBE=5 TSRE=4
        btst    #4,d0
        beq.s   .a
        bset    #24,d6
.a      btst    #5,d0
        beq.s   .b
        bset    #25,d6
.b      move.w  #$012a,SERDAT           ; 1st '*'
        moveq   #49,d1
.t1     btst    #5,SERDATR
        bne.s   .t1ok
        dbra    d1,.t1
        bra.s   .t1x
.t1ok   bset    #26,d6
        btst    #4,SERDATR
        bne.s   .t1x
        bset    #27,d6
.t1x    move.w  #$012a,SERDAT           ; 2nd '*'
        move.b  SERDATR,d0
        btst    #5,d0
        bne.s   .c
        bset    #28,d6
.c      btst    #4,d0
        bne.s   .d
        bset    #29,d6
.d      move.w  #4095,d1                ; time until TBE
.t2     btst    #5,SERDATR
        bne.s   .t2ok
        dbra    d1,.t2
        bset    #30,d6
.t2ok   moveq   #0,d0
        move.w  #4095,d0
        sub.w   d1,d0
        cmp.w   #4095,d0
        bls.s   .e
        move.w  #4095,d0
.e      lsl.l   #8,d0
        lsl.l   #4,d0
        or.l    d0,d6
        move.w  #4095,d1                ; then time until TSRE
.t3     btst    #4,SERDATR
        bne.s   .t3ok
        dbra    d1,.t3
        bset    #31,d6
.t3ok   moveq   #0,d0
        move.w  #4095,d0
        sub.w   d1,d0
        cmp.w   #4095,d0
        bls.s   .f
        move.w  #4095,d0
.f      or.w    d0,d6
        move.l  d6,a4
        moveq   #0,d6

; --- Phase 3: overlay off, chip RAM ---
ovl_off:
        COLOR   COL_RAM
        move.b  #$02,CIAA+C_PRA         ; OVL=0, LED off
        move.b  #$03,CIAA+C_DDRA
        sub.l   a0,a0
        move.l  #$12345678,(a0)
        move.l  #$edcba987,8(a0)
        cmp.l   #$11144ef9,(a0)
        bne.s   .ok
        bset    #6,d5
.ok     swap    d2
        move.b  d5,d2                   ; flags -> d2[23:16]
        swap    d2
        moveq   #0,d5

test_databus:                           ; word at $0, float defeated via $2
        lea     dpats(pc),a1
        moveq   #(dpats_end-dpats)/2-1,d1
        sub.l   a0,a0
.db     move.w  (a1)+,d0
        move.w  d0,(a0)
        not.w   d0
        move.w  d0,2(a0)
        not.w   d0
        move.w  (a0),d6
        eor.w   d0,d6                   ; diff
        move.w  d6,d7
        and.w   d0,d7                   ; written 1, read 0
        swap    d5
        or.w    d7,d5
        swap    d5
        not.w   d0
        and.w   d0,d6                   ; written 0, read 1
        or.w    d6,d5
        dbra    d1,.db
        moveq   #0,d6
        moveq   #0,d7

test_addr:                              ; unique tag at 0 and at 1<<n
        moveq   #1,d1
.aw1    moveq   #0,d0
        bset    d1,d0
        move.l  d0,a0
        move.w  d1,d7
        or.w    #$a500,d7
        move.w  d7,(a0)
        addq.w  #1,d1
        cmp.w   #21,d1
        bne.s   .aw1
        sub.l   a0,a0
        move.w  #$5a00,(a0)
        lea     .ac1(pc),a5
        bra     addr_check
.ac1    sub.l   a0,a0                   ; again, base first, lines descending
        move.w  #$5a00,(a0)
        moveq   #20,d1
.aw2    moveq   #0,d0
        bset    d1,d0
        move.l  d0,a0
        move.w  d1,d7
        or.w    #$a500,d7
        move.w  d7,(a0)
        subq.w  #1,d1
        bne.s   .aw2
        lea     .ac2(pc),a5
        bra     addr_check
.ac2
test_alias:                             ; does Agnus fold $80000/$100000 onto $0?
        lea     $80000,a1               ; A19: 512K Agnus aliases here
        lea     .al1(pc),a5
        bra     alias_step
.al1    ror.l   #8,d0                   ; code bit 0 -> d6 bit 21, bit 1 -> 22
        ror.l   #3,d0
        or.l    d0,d6
        lea     $100000,a1              ; A20: 512K and 1M Agnus alias here
        lea     .al2(pc),a5
        bra     alias_step
.al2    btst    #0,d0                   ; code bit 0 -> d6 bit 23
        beq.s   .al3
        bset    #23,d6
.al3    btst    #1,d0                   ; code bit 1 -> d6 bit 31
        beq.s   .al4
        bset    #31,d6
.al4    moveq   #0,d7
test_bytelanes:
        lea     $10.w,a0
        move.w  #0,(a0)
        move.b  #$12,(a0)
        move.b  #$34,1(a0)
        move.w  #$ffff,2(a0)
        move.w  (a0),d0
        move.w  d0,d7
        lsr.w   #8,d7
        cmp.b   #$12,d7
        beq.s   .u
        bset    #24,d6
.u      cmp.b   #$34,d0
        beq.s   .l
        bset    #25,d6
.l      moveq   #0,d7

test_march:                             ; top = decoded size (alias test), in sp
        sub.l   a0,a0                   ; 68020+? lea 0(a0,d0.w*2),a1: the
        moveq   #1,d0                   ; 68000/010 ignore the scale -> 1
        dc.w    $43f0,$0200
        cmpa.w  #2,a1
        bne.s   .c16
        bset    #23,d2                  ; flag 7: 32-bit march layout
.c16
        move.l  #RAMTOP,d0              ; (no stack in use; sp reset after)
        btst    #31,d6                  ; A20 code 2 (alias)?
        beq.s   .top
        btst    #23,d6
        bne.s   .top
        move.l  #$100000,d0             ; Agnus decodes 1 MB
        btst    #22,d6                  ; A19 code 2 (alias)?
        beq.s   .top
        btst    #21,d6
        bne.s   .top
        move.l  #$80000,d0              ; Agnus decodes 512K
.top    move.l  d0,sp
        sub.l   a3,a3
        moveq   #-1,d0
        move.l  d0,a2
        move.l  a3,usp
march_w1:                               ; pass 1: write address
        COLOR   COL_MW1
        sub.l   a0,a0
.w      move.l  a0,d0
        move.l  d0,(a0)+
        addq.l  #4,d0
        move.l  d0,(a0)+
        addq.l  #4,d0
        move.l  d0,(a0)+
        addq.l  #4,d0
        move.l  d0,(a0)+
        cmpa.l  sp,a0
        bne.s   .w
march_v1:
        COLOR   COL_MV1
        sub.l   a0,a0
        sub.l   a1,a1                   ; pass 1
.v      move.l  a0,d1
        cmp.l   (a0)+,d1
        bne.s   .f
.n      cmpa.l  sp,a0
        bne.s   .v
        bra.s   march_w2
.f      lea     .n(pc),a5
        bra     mfail
march_w2:                               ; pass 2: write ~address
        COLOR   COL_MW2
        sub.l   a0,a0
.w      move.l  a0,d0
        not.l   d0
        move.l  d0,(a0)+
        subq.l  #4,d0
        move.l  d0,(a0)+
        subq.l  #4,d0
        move.l  d0,(a0)+
        subq.l  #4,d0
        move.l  d0,(a0)+
        cmpa.l  sp,a0
        bne.s   .w
march_v2:
        COLOR   COL_MV2
        sub.l   a0,a0
        move.w  #1,a1                   ; pass 2
.v      move.l  a0,d1
        not.l   d1
        cmp.l   (a0)+,d1
        bne.s   .f
.n      cmpa.l  sp,a0
        bne.s   .v
        bra.s   march_done
.f      lea     .n(pc),a5
        bra     mfail
march_done:

vectors_to_ram:                         ; RAM vectors -> ROM stubs
        lea     $1000.w,sp
        lea     8.w,a0
        move.l  #EXC_BASE+2*8,d0
        move.w  #253,d1
.cv     move.l  d0,(a0)+
        addq.l  #8,d0
        dbra    d1,.cv

; --- Phase 4: blitter (Agnus DMA into chip RAM, low and high) ---
test_blit_lo:
        COLOR   COL_BLIT
        lea     $1000.w,a0
        lea     .r1(pc),a5
        bra     blit_test
.r1     or.w    d0,d4
        tst.w   d0
        beq.s   .a
        bset    #27,d6
.a      btst    #16,d0
        beq.s   test_blit_hi
        bset    #26,d6
test_blit_hi:                           ; skip if $180000 is not decoded
        btst    #31,d6                  ; (A20 alias: would hit low RAM)
        beq.s   .go
        btst    #23,d6
        beq.s   serial_out
.go     lea     $180000,a0
        lea     .r2(pc),a5
        bra     blit_test
.r2     or.w    d0,d4
        tst.w   d0
        beq.s   .a
        bset    #29,d6
.a      btst    #16,d0
        beq.s   serial_out
        bset    #28,d6

; --- Phase 5: serial ---
serial_out:
        COLOR   COL_SOUT
        move.w  #$0800,ADKCON           ; UARTBRK off
        move.w  #368,d0                 ; PAL 9600
        btst    #28,d3                  ; VPOSR bit 12 = NTSC
        beq.s   .p
        move.w  #371,d0                 ; NTSC 9600
.p      move.w  d0,SERPER
PR      macro
        lea     \1(pc),a0
        lea     .s\@(pc),a5
        bra     puts
.s\@    move.l  \2,a1
        lea     .h\@(pc),a5
        bra     hex8
.h\@
        endm
        PR      s_d2,d2
        PR      s_d3,d3
        PR      s_d4,d4
        PR      s_d5,d5
        PR      s_d6,d6
        PR      s_d7,d7
        PR      s_a3,a3
        PR      s_a2,a2
        PR      s_usp,usp
        PR      s_a4,a4
        lea     s_end(pc),a0
        lea     verdict(pc),a5
        bra     puts

; --- Phase 5b: pass/fail screen colour. A quick summary only: it assumes
; every decoded chip RAM byte is fitted; smashdecode.py has the details.
; Uses only d0/d1 (scratch); the result registers are not changed.
verdict:
        move.l  d2,d0                   ; CIA data errors, flags 0-6
        and.l   #$007fffff,d0           ; (DENISEID: OCS returns junk)
        cmp.l   #$003f0000,d0           ; timers, ICR, beam, VERTB; no OVL
        bne.s   .bad
        tst.w   d3                      ; DMACON readback
        bne.s   .bad
        tst.l   d4                      ; INTENA readback, blitter data
        bne.s   .bad
        tst.l   d5                      ; data bus at $0
        bne.s   .bad
        tst.l   d7                      ; march
        bne.s   .bad
        move.l  a3,d0
        bne.s   .bad
        move.l  a4,d0                   ; Paula: TBE/TSRE as expected,
        and.l   #$ff000000,d0           ; no timeout
        cmp.l   #$3f000000,d0
        bne.s   .bad
        move.l  d6,d0                   ; byte lanes, blitter
        and.l   #$3f000000,d0
        bne.s   .bad
        move.l  d6,d0                   ; A19 alias test inconclusive?
        and.l   #$00600000,d0
        cmp.l   #$00600000,d0
        beq.s   .bad
        move.l  #$1fffff,d1             ; base + A1-A20 tags
        btst    #31,d6                  ; A20 code 2 or 3
        beq.s   .n20
        btst    #23,d6                  ; code 3: inconclusive
        bne.s   .bad
        and.l   #$0ffffe,d1             ; A20 aliases: its tag lands on $0
.n20    btst    #22,d6                  ; A19 code 2
        beq.s   .n19
        and.l   #$07fffe,d1             ; A19 aliases too
.n19    and.l   d6,d1
        bne.s   .bad
        COLOR   COL_PASS
        bra.s   report
.bad    COLOR   COL_FAIL

; --- Phase 6: report through the ROM fetch trace ---
ri      set     0
RBYTE   macro                           ; report d1[31:24], rotating d1
        rol.l   #8,d1
        moveq   #0,d0
        move.b  d1,d0
        lsl.w   #2,d0
        lea     RPT_BASE+ri*$400,a0
        lea     .r\@(pc),a5
        jmp     (a0,d0.w)
.r\@
ri      set     ri+1
        endm
RLONG   macro
        move.l  \1,d1
        RBYTE
        RBYTE
        RBYTE
        RBYTE
        endm
report:
        RLONG   d2
        RLONG   d3
        RLONG   d4
        RLONG   d5
        RLONG   d6
        RLONG   d7
        RLONG   a3
        RLONG   a2
        move.l  usp,a1
        RLONG   a1
        RLONG   a4
done:
        stop    #$2700
        bra.s   done

; ---------------------------------------------------------------------
; cia_test: a0 = CIA PRA address. Out: d0.b data err, d1.b flags
; (bit0 timer A counts, bit1 ICR TA set). Uses d3,d4,a1. Return (a5).
cia_test:
        moveq   #0,d0
        move.b  #0,C_CRA(a0)
        move.b  #0,C_CRB(a0)
        lea     cpats(pc),a1
        moveq   #cpats_end-cpats-1,d4
.pl     move.b  (a1)+,d1
        move.b  d1,C_TALO(a0)
        move.b  d1,C_TBHI(a0)
        not.b   d1
        move.b  d1,C_TAHI(a0)
        move.b  d1,C_TBLO(a0)
        move.b  #$10,C_CRA(a0)          ; force load, stay stopped
        move.b  #$10,C_CRB(a0)
        move.b  C_TAHI(a0),d3
        eor.b   d1,d3
        or.b    d3,d0
        move.b  C_TBLO(a0),d3
        eor.b   d1,d3
        or.b    d3,d0
        not.b   d1
        move.b  C_TALO(a0),d3
        eor.b   d1,d3
        or.b    d3,d0
        move.b  C_TBHI(a0),d3
        eor.b   d1,d3
        or.b    d3,d0
        dbra    d4,.pl
        moveq   #0,d1
        move.b  #$ff,C_TALO(a0)         ; timer A counting?
        move.b  #$ff,C_TAHI(a0)
        move.b  #$11,C_CRA(a0)          ; start, force load, continuous
        move.b  C_TAHI(a0),d3
        move.w  #2000,d4
.d1     dbra    d4,.d1
        cmp.b   C_TAHI(a0),d3
        beq.s   .nc
        bset    #0,d1
.nc     move.b  #0,C_CRA(a0)
        move.b  C_ICR(a0),d3            ; clear ICR
        move.b  #$10,C_TALO(a0)
        move.b  #$00,C_TAHI(a0)
        move.b  #$19,C_CRA(a0)          ; one-shot, start, force load
        move.w  #300,d4
.d2     dbra    d4,.d2
        move.b  C_ICR(a0),d3
        btst    #0,d3
        beq.s   .ni
        bset    #1,d1
.ni     move.b  #0,C_CRA(a0)
        jmp     (a5)

; addr_check: tags written by test_addr; sets fail bits in d6.
addr_check:
        sub.l   a0,a0
        cmp.w   #$5a00,(a0)
        beq.s   .b
        bset    #0,d6
.b      moveq   #1,d1
.l      moveq   #0,d0
        bset    d1,d0
        move.l  d0,a0
        move.w  d1,d7
        or.w    #$a500,d7
        cmp.w   (a0),d7
        beq.s   .n
        bset    d1,d6
.n      addq.w  #1,d1
        cmp.w   #21,d1
        bne.s   .l
        moveq   #0,d7
        jmp     (a5)

; alias_step: a1 = address to test against $0. Writes $0000 to $0, then
; $FFFF to (a1), then $0000 to $2 (so a floating bus reads 0), then counts
; the 1 bits read back at $0. Majority vote tolerates up to 7 bad data bits.
; Returns d0 = 1 no alias, 2 alias ((a1) landed on $0), 3 inconclusive.
alias_step:
        sub.l   a0,a0
        move.w  #0,(a0)
        move.w  #$ffff,(a1)
        move.w  #0,2(a0)
        move.w  (a0),d0
        moveq   #0,d7
.pc     add.w   d0,d0
        bcc.s   .z
        addq.w  #1,d7
.z      tst.w   d0
        bne.s   .pc
        cmp.w   #8,d7
        blt.s   .one
        beq.s   .three
        moveq   #2,d0
        jmp     (a5)
.one    moveq   #1,d0
        jmp     (a5)
.three  moveq   #3,d0
        jmp     (a5)

; mfail: d1 = expected, a0 = past failing long, a1 = pass (0/1)
mfail:
        move.l  -4(a0),d0
        eor.l   d1,d0                   ; diff
        cmpa.l  #-1,a2
        bne.s   .nf
        lea     -4(a0),a2
        move.l  d0,a6
        move.l  a6,usp
        cmpa.w  #0,a1
        beq.s   .nf
        bset    #30,d6
.nf     btst    #23,d2                  ; 68020+: keep word halves
        bne.s   .wide
        move.l  d0,d1
        swap    d1
        or.w    d1,d0                   ; fold both words
        move.l  a0,d1
        subq.l  #4,d1
        swap    d1
        lsr.w   #3,d1
        and.w   #3,d1                   ; 512K region
        beq.s   .r0
        subq.w  #1,d1
        beq.s   .r1
        subq.w  #1,d1
        beq.s   .r2
        exg     a3,d7                   ; region 3: a3[15:0]
        or.w    d0,d7
        exg     a3,d7
        jmp     (a5)
.r2     exg     a3,d7                   ; region 2: a3[31:16]
        swap    d7
        or.w    d0,d7
        swap    d7
        exg     a3,d7
        jmp     (a5)
.r1     or.w    d0,d7                   ; region 1: d7[15:0]
        jmp     (a5)
.r0     swap    d7                      ; region 0: d7[31:16]
        or.w    d0,d7
        swap    d7
        jmp     (a5)
.wide   move.l  a0,d1                   ; bank = A20 of the failing long
        subq.l  #4,d1
        btst    #20,d1
        bne.s   .b1
        or.l    d0,d7                   ; bank 0: d7 = [word+0 | word+2]
        jmp     (a5)
.b1     exg     a3,d7                   ; bank 1: a3
        or.l    d0,d7
        exg     a3,d7
        jmp     (a5)

; blit_test: a0 = target. Fills 4 rows x 8 words with $5A5A (D=A, A off).
; Out: d0[15:0] data err bits, d0 bit 16 = BBUSY timeout. Uses d1,a1,a6.
blit_test:
        move.l  a0,a1
        moveq   #39,d1
.c      move.w  #0,(a1)+
        dbra    d1,.c
        move.w  #$7fff,DMACON
        move.w  #$8240,DMACON           ; DMAEN | BLTEN
        move.w  #$01f0,BLTCON0          ; USED, D = A
        move.w  #0,BLTCON1
        move.w  #$ffff,BLTAFWM
        move.w  #$ffff,BLTALWM
        move.l  a0,BLTDPT
        move.w  #0,BLTDMOD
        move.w  #$5a5a,BLTADAT
        move.w  #(4<<6)|8,BLTSIZE
        moveq   #0,d0
        tst.w   DMACONR                 ; BBUSY quirk: give Agnus time to
        tst.w   DMACONR                 ; start the blit (fast CPUs, e.g.
        tst.w   DMACONR                 ; 68030, poll before BBUSY is set)
        tst.w   DMACONR
        moveq   #-1,d1
.w      btst    #6,DMACONR
        bne.s   .wn
        btst    #6,DMACONR              ; must read idle twice in a row
        beq.s   .bd
.wn     dbra    d1,.w
        bset    #16,d0
.bd     move.w  #$7fff,DMACON
        move.l  a0,a1
        lea     64(a0),a6
.v      move.w  (a1)+,d1
        eor.w   #$5a5a,d1
        or.w    d1,d0
        cmpa.l  a6,a1
        bne.s   .v
        lea     16(a1),a6               ; next 8 words must still be 0
.z      move.w  (a1)+,d1
        or.w    d1,d0
        cmpa.l  a6,a1
        bne.s   .z
        jmp     (a5)

; putc: d0 = char. Uses d1. Return (a6).
putc:
        moveq   #-1,d1
.w      btst    #5,SERDATR              ; TBE
        bne.s   .t
        dbra    d1,.w
.t      and.w   #$ff,d0
        or.w    #$100,d0
        move.w  d0,SERDAT
        jmp     (a6)

; puts: a0 = string. Return (a5).
puts:
        move.b  (a0)+,d0
        beq.s   .e
        lea     puts(pc),a6
        bra     putc
.e      jmp     (a5)

; hex8: a1 = value. Return (a5).
HEXDIG  macro
        move.l  a1,d0
        moveq   #\1,d1
        lsr.l   d1,d0
        and.w   #15,d0
        lea     hexchars(pc),a0
        move.b  (a0,d0.w),d0
        lea     .h\@(pc),a6
        bra     putc
.h\@
        endm
hex8:
        HEXDIG  28
        HEXDIG  24
        HEXDIG  20
        HEXDIG  16
        HEXDIG  12
        HEXDIG  8
        HEXDIG  4
        HEXDIG  0
        jmp     (a5)

hexchars: dc.b  "0123456789ABCDEF"
s_d2:   dc.b    13,10,"KSDIAG d2=",0
s_d3:   dc.b    " d3=",0
s_d4:   dc.b    " d4=",0
s_d5:   dc.b    " d5=",0
s_d6:   dc.b    " d6=",0
s_d7:   dc.b    " d7=",0
s_a3:   dc.b    " a3=",0
s_a2:   dc.b    " a2=",0
s_usp:  dc.b    " usp=",0
s_a4:   dc.b    " a4=",0
s_end:  dc.b    13,10,0
cpats:  dc.b    $00,$ff,$55,$aa,$01,$02,$04,$08,$10,$20,$40,$80
        dc.b    $fe,$fd,$fb,$f7,$ef,$df,$bf,$7f
cpats_end:
        even
dpats:  dc.w    $0000,$ffff,$5555,$aaaa
        dc.w    $0001,$0002,$0004,$0008,$0010,$0020,$0040,$0080
        dc.w    $0100,$0200,$0400,$0800,$1000,$2000,$4000,$8000
        dc.w    $fffe,$fffd,$fffb,$fff7,$ffef,$ffdf,$ffbf,$ff7f
        dc.w    $feff,$fdff,$fbff,$f7ff,$efff,$dfff,$bfff,$7fff
dpats_end:
code_end:

; ---------------------------------------------------------------------
        org     EXC_BASE
exc_stubs:
        rept    256
        stop    #$2700
        bra.s   *-4
        dc.w    0
        endr

        org     RPT_BASE
rpt_tables:
        rept    40*256
        jmp     (a5)
        nop
        endr
rpt_end:

        org     $fffff0                 ; 68000 interrupt vector numbers
        dc.w    $0018,$0019,$001a,$001b,$001c,$001d,$001e,$001f
