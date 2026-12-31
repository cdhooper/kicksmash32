#
# Makefile to build AmigaOS/68k tools using Bebbo's GCC cross-compiler.
#

SMASH_PROG   := smash
STOOL_PROG   := smashtool
FS_PROG      := smashfs
FTP_PROG     := smashftp
FSROM_PROG   := smashfsrom
FSROM_PROG_D := smashfsrom_d
SWITCH_PROG  := romswitch
NET_PROG     := smashnet
NETDRV_PROG  := smashnet.device

ALL_PROGS    := $(SMASH_PROG) $(STOOL_PROG) $(FS_PROG) $(FTP_PROG) \
                $(FSROM_PROG) $(FSROM_PROG_D) $(SWITCH_PROG) $(NET_PROG) \
                $(NETDRV_PROG)

OBJDIR       := objs
ROM_OBJDIR   := objs.rom
ROM_OBJDIR_D := objs.rom_d
NETDRV_OBJDIR := objs.netdrv
# 68k CRC-32 for AmigaOS programs (ROM programs have their own in sm_msg_core.c)
CRC32_C      := crc32_68k.c
SMASH_SRCS   := smash.c smash_flash.c smash_flash_cli.c smash_fw.c sm_msg.c \
		sm_msg_core.c cpu_control.c $(CRC32_C)
SMASH_HDRS   := cpu_control.h sm_msg.h sm_file.h host_cmd.h smash.h \
		smash_flash.h smash_flash_cli.h smash_fw.h ../fw/smash_cmd.h \
		../fw/crc32.h
STOOL_SRCS   := smashtool.c smash_flash.c smash_fw.c sm_msg.c sm_msg_core.c \
		cpu_control.c $(CRC32_C)
STOOL_HDRS   := cpu_control.h sm_msg.h host_cmd.h smash_flash.h smash_fw.h \
                ../fw/smash_cmd.h ../fw/crc32.h
FS_SRCS      := fs_hand.c fs_timer.c fs_vol.c fs_packet.c \
		printf.c sm_msg.c sm_msg_core.c sm_file.c cpu_control.c $(CRC32_C)
FS_HDRS	     := fs_hand.h fs_packet.h fs_timer.h fs_vol.h printf.h
FTP_SRCS     := smashftp.c smashftp_cli.c sm_msg.c sm_msg_core.c cpu_control.c \
		readline.c sm_file.c $(CRC32_C)
FTP_HDRS     := smashftp.h smashftp_cli.h readline.h
# smashfsrom is built with NO_DEBUG, which removes all printf() calls, so
# printf.c is only linked into smashfsrom_d (see FSROM_OBJS_D below).
FSROM_SRCS   := fs_rom.c \
		fs_hand.c fs_timer.c fs_vol.c fs_packet.c \
		sm_msg.c sm_file.c cpu_control.c \
		my_createtask.c sm_msg_core.c rom_string.c fs_rom_end.c
SWITCH_SRCS  := romswitch.c sm_msg.c cpu_control.c printf.c \
		sm_msg_core.c fs_rom_end.c
# smashnet is built two ways from the same sources:
#   smashnet         program which installs a transient smashnet.device
#   smashnet.device  disk-loadable driver (-DSMASHNET_DEVICE, objs.drv/)
NET_COMMON   := smashnet.c sm_msg.c cpu_control.c printf.c \
		sm_msg_core.c sm_net.c sm_rom_alias.c $(CRC32_C)
NET_SRCS     := smashnet_prg.c $(NET_COMMON) fs_rom_end.c
NETDRV_SRCS  := smashnet_drv.c $(NET_COMMON)
NET_HDRS     := smashnet.h sana2.h

CC      := m68k-amigaos-gcc
STRIP   := m68k-amigaos-strip
CFLAGS  := -Wall -Wextra -Wno-pointer-sign -Wno-format -Wno-strict-aliasing
CFLAGS  += -Wno-sign-compare -fomit-frame-pointer -I../fw -m68000 -mtune=68060
CFLAGS_ROMFS := -DROMFS -fbaserel -resident
LDFLAGS_SMASH = -Xlinker -Map=$(OBJDIR)/$@.map -Wa,-a > $(OBJDIR)/$@_prog.lst -mcrt=clib2 -lgcc -lc -lamiga
#LDFLAGS_FS = -Xlinker -Map=$(OBJDIR)/$@.map -Wa,-a > $(OBJDIR)/$@_prog.lst -nostdlib -lgcc -lamiga -lc
LDFLAGS_FS = -Xlinker -Map=$(OBJDIR)/$@.map -Wa,-a > $(OBJDIR)/$@_prog.lst -lgcc -lamiga -noixemul
LDFLAGS_FTP = -Xlinker -Map=$(OBJDIR)/$@.map -Wa,-a > $(OBJDIR)/$@_prog.lst -mcrt=clib2 -lgcc -lc -lamiga

BUILD_TIMESTAMP := $(shell date '+%Y-%m-%d %H:%M:%S')
DATE := $(word 1,$(BUILD_TIMESTAMP))
TIME := $(word 2,$(BUILD_TIMESTAMP))
CFLAGS += -DBUILD_DATE=\"$(DATE)\" -DBUILD_TIME=\"$(TIME)\"

# The below makes smashftp huge
#LDFLAGS_FTP = -Xlinker -Map=$(OBJDIR)/$@.map -Wa,-a > $(OBJDIR)/$@.lst -lgcc -lc -lamiga -noixemul

# Driver: no startup code and no libc initialization (the driver supplies
# SysBase, malloc, free and atexit itself). Same recipe as the ROM builds.
LDFLAGS_NETDRV = -nostdlib -lgcc -lamiga -lc -nostartfiles -mcrt=clib2

LDFLAGS_FSROM = -nostdlib -lgcc -lamiga -lc -Xlinker --verbose -Tfs_rom.ld -mcrt=clib2 -fbaserel
# Do not use -ffunction-sections for the ROM builds: this toolchain's linker
# mislinks PC-relative calls between sections of the same object (most calls
# land at the wrong address), which crashes the ROM at cold start.
LDFLAGS_SWITCH = -nostdlib -lgcc -lamiga -lc -Xlinker --verbose -Tfs_rom.ld -mcrt=clib2 -fbaserel

VERSION := $(shell awk '/Version/{print $$2}' ../fw/version.c)
CFLAGS += -DVERSION=\"$(VERSION)\"
PROGVER := kicksmash_$(VERSION)

NDK_PATH := /opt/amiga/m68k-amigaos/ndk-include
VASM     := vasmm68k_mot

CFLAGS  += -Os
QUIET   := @

# Enable to completely turn off debug output (smashfs is about 5K smaller)
#CFLAGS += -NO_DEBUG

#LDFLAGS_FTP += -g
#LDFLAGS += -g
#CFLAGS  += -g


#
# Allowing links opens security risk for remote mounts because anything
# the user running hostsmash can access may then be potentially linked
# and accessed by the Amiga
CFLAGS += -DALLOW_CREATE_LINK

# If verbose is specified with no other targets, then build everything
ifeq ($(MAKECMDGOALS),verbose)
verbose: all
endif
ifeq (,$(filter verbose timed, $(MAKECMDGOALS)))
QUIET   := @
else
QUIET   :=
endif

ifeq (, $(shell which $(CC) 2>/dev/null ))
$(error "No $(CC) in PATH: maybe do PATH=$$PATH:/opt/amiga162rc29/bin")
endif

ICONS        := smashfs.info

all: $(ALL_PROGS) $(ICONS)
	@:

smashfs.info: gen_smashfs_icon.py
	@echo Building $@
	$(QUIET)python3 gen_smashfs_icon.py $@

gdb:
	m68k-amigaos-gdb $(SMASH_PROG)

TEST :=
#$(info depend $(patsubst %,$(2)/%,$(filter-out $(2)/%,$(basename $(notdir $(1))).o)) $(filter $(2)/%,$(basename $(1)).o): $(1))
define DEPEND_SRC
# The following line creates a rule for an object file to depend on a
# given source file.
$(patsubst %,$(2)/%,$(filter-out $(2)/%,$(basename $(notdir $(1))).o)) $(filter $(2)/%,$(basename $(1)).o): $(1)
# The following line adds that object to macro containing the list of objects
$(3) += $(patsubst %,$(2)/%,$(filter-out $(2)/%,$(basename $(notdir $(1))).o))
endef

$(foreach SRCFILE,$(SMASH_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),SMASH_OBJS)))
$(foreach SRCFILE,$(STOOL_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),STOOL_OBJS)))
$(foreach SRCFILE,$(FS_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),FS_OBJS)))
$(foreach SRCFILE,$(FTP_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),FTP_OBJS)))
$(foreach SRCFILE,$(FSROM_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(ROM_OBJDIR),FSROM_OBJS)))
$(foreach SRCFILE,$(FSROM_SRCS) printf.c,$(eval $(call DEPEND_SRC,$(SRCFILE),$(ROM_OBJDIR_D),FSROM_OBJS_D)))
$(foreach SRCFILE,$(SWITCH_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(ROM_OBJDIR_D),SWITCH_OBJS)))
$(foreach SRCFILE,$(NET_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),NET_OBJS)))
$(foreach SRCFILE,$(NETDRV_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(NETDRV_OBJDIR),NETDRV_OBJS)))

OBJS := $(sort $(SMASH_OBJS) $(STOOL_OBJS) $(FS_OBJS) $(FTP_OBJS) $(FSROM_OBJS) $(FSROM_OBJS_D) $(SWITCH_OBJS) $(NET_OBJS) $(NETDRV_OBJS))

# Add special flags for ROMable code
$(FSROM_OBJS):: CFLAGS += $(CFLAGS_ROMFS) -DNO_DEBUG
$(FSROM_OBJS_D):: CFLAGS += $(CFLAGS_ROMFS)
$(SWITCH_OBJS):: CFLAGS += $(CFLAGS_ROMFS)
# Driver build: same sources as the program, different defines
$(NETDRV_OBJS):: CFLAGS += -DSMASHNET_DEVICE
#$(NETDRV_OBJS):: CFLAGS += -DSMASHNET_DRV_SERIAL_DEBUG
#$(NETDRV_OBJS):: CFLAGS += -DSMASHNET_DRV_TRACE
#$(FSROM_OBJS):: CFLAGS += -flto
#LDFLAGS_FSROM += -flto -O2

$(FSROM_OBJS) $(FSROM_OBJS_D) $(SWITCH_OBJS): | $(ROM_OBJDIR)
$(FSROM_OBJS_D): | $(ROM_OBJDIR_D)
$(NETDRV_OBJS): | $(NETDRV_OBJDIR)

.PHONY: version_rebuild

UP_VERSION := $(OBJDIR)/update_version
$(UP_VERSION): ../fw/version.c | $(OBJDIR)
	touch $@

$(OBJDIR)/fs_hand.o $(OBJDIR)/smash.o $(OBJDIR)/smashftp.o $(OBJDIR)/smashnet.o $(OBJDIR)/smashtool.o $(NETDRV_OBJDIR)/smashnet_drv.o $(ROM_OBJDIR)/fs_rom.o $(ROM_OBJDIR_D)/fs_rom.o $(ROM_OBJDIR_D)/romswitch.o: $(UP_VERSION)

$(OBJS): Makefile $(SMASH_HDRS) | $(OBJDIR)
	@echo Building $@
	$(QUIET)$(CC) $(CFLAGS) -c $(filter %.c,$^) -Wa,-a,-ad >$(@:.o=.lst) -o $@

$(FS_OBJS) $(FSROM_OBJS) $(FSROM_OBJS_D): $(FS_HDRS)
$(FTP_OBJS): $(FTP_HDRS)
$(NET_OBJS) $(NETDRV_OBJS): $(NET_HDRS)

$(SMASH_PROG): $(SMASH_OBJS)
$(STOOL_PROG): $(STOOL_OBJS)
$(FTP_PROG): $(FTP_OBJS)
$(FSROM_PROG): $(FSROM_OBJS) fs_rom.ld
$(FSROM_PROG_D): $(FSROM_OBJS_D) fs_rom.ld
$(SWITCH_PROG): $(SWITCH_OBJS) fs_rom.ld

$(SMASH_PROG) $(STOOL_PROG):
	@echo Building $@
	$(QUIET)$(CC) $^ $(LDFLAGS_SMASH) -o $@

$(FTP_PROG):
	@echo Building $@
	$(QUIET)$(CC) $^ $(LDFLAGS_FTP) -o $@

$(FSROM_PROG):
	@echo Building $@
	$(QUIET)$(CC) $(filter %.o,$^) $(LDFLAGS_FSROM) -Xlinker -Map=$(ROM_OBJDIR)/$@.map -Wa,-a,-ad > $(ROM_OBJDIR)/$@.lst -nostartfiles -o $(ROM_OBJDIR)/$@
	$(QUIET)$(STRIP) -o $@ $(ROM_OBJDIR)/$@

$(FSROM_PROG_D):
	@echo Building $@
	$(QUIET)$(CC) $(filter %.o,$^) $(LDFLAGS_FSROM) -Xlinker -Map=$(ROM_OBJDIR_D)/$@.map -Wa,-a,-ad > $(ROM_OBJDIR_D)/$@.lst -nostartfiles -o $(ROM_OBJDIR_D)/$@
	$(QUIET)$(STRIP) -o $@ $(ROM_OBJDIR_D)/$@

$(SWITCH_PROG):
	@echo Building $@
	$(QUIET)$(CC) $(filter %.o,$^) $(LDFLAGS_SWITCH) -Xlinker -Map=$(ROM_OBJDIR)/$@.map -Wa,-a,-ad > $(ROM_OBJDIR)/$@.lst -nostartfiles -o $@

$(FS_PROG): $(FS_OBJS)
	@echo Building $@
	$(QUIET)$(CC) $(FS_OBJS) $(LDFLAGS_FS) -o $@

$(NET_PROG): $(NET_OBJS)
	@echo Building $@
	$(QUIET)$(CC) $(NET_OBJS) $(LDFLAGS_FS) -o $@

$(NETDRV_PROG): $(NETDRV_OBJS)
	@echo Building $@
	$(QUIET)$(CC) $(NETDRV_OBJS) $(LDFLAGS_NETDRV) -Xlinker -Map=$(NETDRV_OBJDIR)/$@.map -o $(NETDRV_OBJDIR)/$@
	$(QUIET)$(STRIP) -o $@ $(NETDRV_OBJDIR)/$@

$(OBJDIR) $(ROM_OBJDIR) $(ROM_OBJDIR_D) $(NETDRV_OBJDIR):
	mkdir -p $@

ZIPFILE := $(PROGVER).zip
LHAFILE := $(PROGVER).lha
DISK	:= $(PROGVER).adf

zip:
	@echo Building $(ZIPFILE)
	$(QUIET)rm -rf $(ZIPFILE) $(PROGVER)
	$(QUIET)mkdir $(PROGVER)
	$(QUIET)cp -p $(ALL_PROGS) $(ICONS) $(PROGVER)/
	$(QUIET)zip -rq $(ZIPFILE) $(PROGVER)
	$(QUIET)rm -rf $(PROGVER)

lha:
	@echo Building $(LHAFILE)
	$(QUIET)rm -rf $(LHAFILE) $(PROGVER)
	$(QUIET)mkdir $(PROGVER)
	$(QUIET)cp -p $(ALL_PROGS) $(ICONS) $(PROGVER)/
	$(QUIET)lha -aq2 $(LHAFILE) $(PROGVER)
	$(QUIET)rm -rf $(PROGVER)

adf:
	xdftool $(DISK) format "$(PROGVER)"
	xdftool $(DISK) makedir kicksmash
	xdftool $(DISK) write romswitch kicksmash/romswitch
	xdftool $(DISK) write smash kicksmash/smash
	xdftool $(DISK) write smashfs kicksmash/smashfs
	xdftool $(DISK) write smashfs.info kicksmash/smashfs.info
	xdftool $(DISK) write smashfsrom kicksmash/smashfsrom
	xdftool $(DISK) write smashfsrom_d kicksmash/smashfsrom_d
	xdftool $(DISK) write smashftp kicksmash/smashftp
	xdftool $(DISK) boot install

clean clean-all:
	@echo Cleaning
	@rm -rf $(OBJS) $(OBJDIR) $(ROM_OBJDIR) $(ROM_OBJDIR_D) $(NETDRV_OBJDIR)

FLINT_FILE=flexelint.lnt
flint:
	flexelint -v -w3 -I/opt/amiga/m68k-amigaos/ndk-include -I/opt/amiga/m68k-amigaos/sys-include -I/opt/amiga/m68k-amigaos/clib2/include flexelint.lnt $(SMASH_SRCS)
