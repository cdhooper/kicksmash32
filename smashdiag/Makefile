#
# Makefile to build smashdiag.rom, the KickSmash trace-only diagnostic ROM
#

VASM ?= /opt/amiga162rc27/bin/vasmm68k_mot

PROGROM := smashdiag.rom

all: $(PROGROM)

$(PROGROM): smashdiag.asm
	$(VASM) -quiet -Fbin -m68000 -no-opt -L smashdiag.lst -o $@ $<

clean clean-all:
	rm -f $(PROGROM) smashdiag.lst smashdiag.bin

.PHONY: all clean clean-all
