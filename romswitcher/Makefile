#
# Makefile to build AmigaOS/68k tools using Bebbo's GCC cross-compiler.
#

# Cross-compiler toolchain prefix (where bin/, lib/, m68k-amigaos/ live)
AMIGA_GCC ?= /opt/amiga
# NDK include path
AMIGA_NDK ?= /opt/amiga

PROGROM	 := switcher.rom
PROGROM512 := switcher512.rom
PROG     := switcher

OBJDIR   := objs
AM	 := ../amiga
FW	 := ../fw
MED_SRCS := med_cmds.c mem_access.c med_cmdline.c med_readline.c \
	    med_cpu.c db_disasm.c
SRCS     := main.c autoconfig.c cache.c keyboard.c pcmds.c \
            picassoiv.c printf.c reset.c scanf.c screen.c serial.c \
            sprite.c strtoll.c strtoull.c timer.c util.c blitter.c \
	    vectors.c mouse.c draw.c intuition.c gadget.c \
	    testdraw.c testgadget.c audio.c $(MED_SRCS) \
	    $(AM)/romswitch.c $(AM)/cpu_control.c $(AM)/sm_msg.c \
	    $(AM)/sm_msg_core.c smash.c $(AM)/smash_flash.c get_cpu.c
ADDOBJS  :=
#ADDOBJS  := $(OBJDIR)/audio0.o

#OBJS    := $(SRCS:%.c=$(OBJDIR)/%.o)
MED_OBJS := $(MED_SRCS:%.c=$(OBJDIR)/%.o)

HOSTCC  := cc
CC      := $(AMIGA_GCC)/bin/m68k-amigaos-gcc
LD      := $(AMIGA_GCC)/bin/m68k-amigaos-ld
OBJCOPY := $(AMIGA_GCC)/bin/m68k-amigaos-objcopy
OBJDUMP := $(AMIGA_GCC)/bin/m68k-amigaos-objdump
GCC_VER := $(shell $(CC) -dumpversion 2>/dev/null)
CFLAGS  := -Wall -Wextra -Wno-pointer-sign -Wno-format -Wno-strict-aliasing
CFLAGS  += -Wno-sign-compare -fomit-frame-pointer
CFLAGS  += -fno-delete-null-pointer-checks
CFLAGS  += -fbaserel -resident -m68000 -mtune=68020-60 -msoft-float
CFLAGS  += -DROMFS -DSTANDALONE -DEMBEDDED_CMD -DAMIGA
CFLAGS  += -DHAVE_SPACE_PHYS
CFLAGS  += -DRAM_BASE=0x00000000
CFLAGS  += -I. -I$(FW) -I$(AM)
#CFLAGS  += -DRAM_BASE=0x07e00000
#LDFLAGS := -nostartfiles -nodefaultlibs -nostdlib
#LDFLAGS += -lgcc -lc -lamiga -Xlinker --verbose -Trom.ld -mcrt=clib2 -fbaserel
LDFLAGS := --nostdlib \
	   --amiga-databss-together \
	   -L$(AMIGA_GCC)/lib \
	   -L$(AMIGA_GCC)/lib/gcc \
	   -L$(AMIGA_GCC)/lib/gcc/m68k-amigaos/$(GCC_VER) \
	   -L$(AMIGA_GCC)/lib/gcc/m68k-amigaos/$(GCC_VER)/libb \
	   -L$(AMIGA_GCC)/m68k-amigaos/lib \
	   -L$(AMIGA_GCC)/m68k-amigaos/lib/libb \

#	   -L$(AMIGA_GCC)/m68k-amigaos/clib2/lib \
#	   -L$(AMIGA_GCC)/m68k-amigaos/clib2/lib/libb
LDFLAGS += -lgcc -lc --verbose
#	   -L$(AMIGA_GCC)/m68k-amigaos/libnix/lib \
#	   -L$(AMIGA_GCC)/m68k-amigaos/libnix/lib/libb
#LDFLAGS += -lgcc -lnix4 --verbose

VERSION := $(shell awk '/Version/{print $$2}' ../fw/version.c)
CFLAGS += -DVERSION=\"$(VERSION)\"
PROGVER := $(PROG)_$(VERSION)

NDK_PATH := $(AMIGA_NDK)/m68k-amigaos/ndk-include
VASM     := vasmm68k_mot

CFLAGS  += -Os

PROG     := switcher

DEHUNK   := $(OBJDIR)/dehunk

# Enable to completely turn off debug output (smashfs is about 5K smaller)
#CFLAGS += -NO_DEBUG

#LDFLAGS_FTP += -g
#LDFLAGS += -g
#CFLAGS  += -g

BUILD_TIMESTAMP := $(shell date '+%Y-%m-%d %H:%M:%S')
DATE := $(word 1,$(BUILD_TIMESTAMP))
TIME := $(word 2,$(BUILD_TIMESTAMP))
CFLAGS += -DBUILD_DATE=\"$(DATE)\" -DBUILD_TIME=\"$(TIME)\"

QUIET   := @
VERBOSE :=

# If verbose is specified with no other targets, then build everything
ifeq ($(MAKECMDGOALS),verbose)
verbose: all
endif
ifeq (,$(filter verbose timed, $(MAKECMDGOALS)))
QUIET   := @
else
QUIET   :=
VERBOSE := -v
endif

ifeq (, $(wildcard $(CC)))
$(error "No $(CC) found: set AMIGA_GCC to your toolchain prefix")
endif

all: $(PROGROM) $(PROGROM512)
	@:

dis:
	$(OBJDUMP) -b binary -D $(PROGROM) -S --adjust-vma=0x00f80000 | less

define DEPEND_SRC
# The following line creates a rule for an object file to depend on a
# given source file.
$(patsubst %,$(2)/%,$(filter-out $(2)/%,$(basename $(notdir $(1))).o)) $(filter $(2)/%,$(basename $(1)).o): $(1)
# The following line adds that object to macro containing the list of objects
$(3) += $(patsubst %,$(2)/%,$(filter-out $(2)/%,$(basename $(notdir $(1))).o))
endef
$(foreach SRCFILE,$(SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),OBJS)))

#$(info $(patsubst %,$(2)/%,$(filter-out $(2)/%,$(basename $(notdir $(1))).o)) $(filter $(2)/%,$(basename $(1)).o): $(1))
#$(info OBJS = $(OBJS))

# Ensure main.o always gets rebuilt when anything else changes (for version)
$(OBJDIR)/main.o: ../fw/version.c $(filter-out $(OBJDIR)/main.o,$(OBJS))

$(OBJS): amiga_chipset.h screen.h printf.h util.h serial.h timer.h
$(OBJDIR)/serial.o: keyboard.h
$(OBJDIR)/sprite.o $(OBJDIR)/vectors.o: sprite.h
$(OBJDIR)/main.o: sprite.h keyboard.h reset.h picassoiv.h
$(OBJDIR)/picassoiv.o: autoconfig.h picassoiv.h timer.h cache.h
$(OBJDIR)/draw.o: draw.h intuition.h
$(OBJDIR)/intuition.o: draw.h intuition.h
$(OBJDIR)/cache.o $(OBJDIR)/main.o $(OBJDIR)/med_cpu.o: $(AM)/cpu_control.h
$(OBJDIR)/med_cpu.o: cpu_fault.h
$(OBJDIR)/smash.o $(OBJDIR)/smash_flash.o: smash.h $(AM)/smash_flash.h
$(OBJDIR)/sm_msg.o $(OBJDIR)/sm_msg_core.o $(OBJDIR)/smash_flash.o: $(AM)/cpu_control.h $(AM)/sm_msg.h $(FW)/smash_cmd.h $(AM)/host_cmd.h

$(MED_OBJS): med_cmdline.h med_cmds.h med_main.h med_readline.h pcmds.h
$(MED_OBJS):: CFLAGS += -Wno-unused-parameter

# get_cpu.c is only top-level assembly with explicitly sized branches,
# assembled for the 68060 so that MOVEC instructions can be written as such.
$(OBJDIR)/get_cpu.o: CFLAGS += -mcpu=68060

$(OBJS): Makefile | $(OBJDIR)
	@echo Building $@
	$(QUIET)$(CC) $(CFLAGS) -c $(filter-out ../fw/version.c,$(filter %.c,$^)) -Wa,-a,-ad >$(@:.o=.lst) -o $@

#$(OBJDIR)/audio0.o: audio0.wav
#	@echo Creating $@
#	$(QUIET)ffmpeg -y -i $^ -f s8 -c:a pcm_s8 -ac 1 -ar 8000 $@.raw 2> /dev/null
#	$(QUIET)$(OBJCOPY) -I binary -O amiga $@.raw $@.t.o $(VERBOSE)
#	$(QUIET)$(OBJCOPY) --rename-section .data=.audio $@.t.o $@ $(VERBOSE)

$(PROG): $(OBJS) $(ADDOBJS) rom.ld

$(PROG):
	@echo Building $@
	$(QUIET)$(LD) $(filter %.o,$^) $(LDFLAGS) -Map=$(OBJDIR)/$@.map > $(OBJDIR)/$@.lst -o $(@:.rom=.exe) -Trom_exe.ld

#
# I use a custom program,dehunk, to create the ROM image. This is because,
# for an unknown reason, m68k-amigaos-objcopy can't recognize the generated
# Amiga executable.
#
$(PROGROM): $(PROG) $(DEHUNK)
	@echo Building $@
#	$(QUIET)$(LD) $(filter %.o,$^) $(LDFLAGS) -Map=$(OBJDIR)/$@.map > $(OBJDIR)/$@.lst -o $@ -Trom.ld
	$(QUIET)$(DEHUNK) $(PROG) $@ $(VERBOSE)

#
# A full 512K image ends with the interrupt vector numbers which the 68000
# reads from ROM on Amigas which don't autovector interrupts in hardware
# (A1000, A500, A2000).
#
$(PROGROM512): $(PROG) $(DEHUNK)
	@echo Building $@
	$(QUIET)$(DEHUNK) -r $(PROG) $@ $(VERBOSE)

$(DEHUNK): dehunk.c
	$(HOSTCC) -o $@ $?

$(OBJDIR):
	mkdir -p $@

clean clean-all:
	@echo Cleaning
	@rm -rf $(OBJS) $(ADDOBJS) $(OBJDIR)
