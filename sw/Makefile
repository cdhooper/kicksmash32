HOSTSMASH_PROG=hostsmash
HOSTSMASH_SRCS=hostsmash.c hostsmash_fs.c hostsmash_net.c hostsmash_dfu.c \
               hostsmash_windrv.c \
               ../fw/version.c ../fw/crc32.c
HSNET_PROG=hostsmash_netif
HSNET_SRCS=hostsmash_netif.c ../fw/version.c
CRCIT_PROG=crcit
CRCIT_SRCS=crcit.c ../fw/crc32.c
CC := gcc
CFLAGS  := -O2 -pthread -Wall -Wpedantic -Wno-variadic-macros
LDFLAGS := -O2 -lpthread
#CFLAGS  += -g
#LDFLAGS += -g

#
# Allowing links opens security risk for remote mounts because anything
# the user running hostsmash can access may then be potentially linked
# and accessed by the Amiga
CFLAGS += -DALLOW_CREATE_LINK

OS := $(shell uname -s)

BUILD_TIMESTAMP := $(shell date '+%Y-%m-%d %H:%M:%S')
DATE := $(word 1,$(BUILD_TIMESTAMP))
TIME := $(word 2,$(BUILD_TIMESTAMP))
CFLAGS += -DBUILD_DATE=\"$(DATE)\" -DBUILD_TIME=\"$(TIME)\"

VERSION := $(shell awk '/Version/{print $$2}' ../fw/version.c)
CFLAGS += -DVERSION=\"$(VERSION)\"

# Get the default target operating system
ifneq (,$(filter $(OS),Windows_NT Windows win))
    TARGET_OS ?= Windows_NT
else
    TARGET_OS ?= $(OS)
endif

# MacOS ARM64 (Apple Silicon) cross-build from an Intel Mac:
#     make macarm64
ifeq ($(TARGET_OS),macarm64)
    ifneq ($(OS),Darwin)
    $(error The macarm64 target must be built on a macOS host)
    endif
    override TARGET_OS := Darwin
    MAC_ARCH := arm64
endif

# Windows
ifneq (,$(filter $(TARGET_OS),Windows_NT Windows win win32 win64))
    CFLAGS := $(filter-out -DALLOW_CREATE_LINK, $(CFLAGS))
    # -static works for Vista+, but doesn't work for XP
    LDFLAGS += -lws2_32 -lwinmm -lsetupapi -lcfgmgr32 -static
    OBJDIR := objs.win64
    HOSTSMASH_SRCS += mingw-realpath.c
    HSNET_SRCS += netif_windows.c
    CC := x86_64-w64-mingw32-gcc

    LIBUSB_REL      := v1.0.30/libusb-1.0.30.7z
    LIBUSB_REL_FILE := $(notdir $(LIBUSB_REL))
    LIBUSB_DIR      := libusb-windows
    LIBUSB_HDR      := $(LIBUSB_DIR)/include/libusb.h
    LIBUSB_CFLAGS   := -I$(LIBUSB_DIR)/include
    LIBUSB_LIBS     := $(LIBUSB_DIR)/MinGW64/static/libusb-1.0.a

    # netif_windows.c talks to the physical NIC via Npcap (the current
    # WinPcap-API-compatible driver/library -- https://npcap.com/),
    # which must be installed on the machine that runs hostsmash_netif.
    # wpcap.dll itself is loaded at *runtime* (LoadLibrary), not linked
    # here, so that a missing Npcap install pops our own explanatory
    # dialog instead of the OS loader's generic "missing DLL" error --
    # see ensure_wpcap_loaded() in netif_windows.c. The Npcap SDK is
    # still needed at build time for pcap.h's type/constant
    # declarations, though. Download the separate "Npcap SDK" zip from
    # https://npcap.com/#download, unpack it somewhere, and point this
    # at it, e.g.:
    #   make win64 NPCAP_SDK_DIR=/path/to/npcap-sdk
    NPCAP_SDK_DIR ?= npcap-sdk
    CFLAGS  += -I$(NPCAP_SDK_DIR)/Include
    LDFLAGS += -liphlpapi -lshell32 -ladvapi32 -luser32
    NPCAP_SDK_ZIP := npcap-sdk-1.16.zip
    NPCAP_HDR     := $(NPCAP_SDK_DIR)/Include/pcap.h
endif
ifneq (,$(filter $(TARGET_OS),win32))
    # Windows 32-bit
    LDFLAGS += -Lmingw_7.5.0_i686  # old version of pthread library for Win XP
    # Newer MinGW headers call the 32-bit time_t functions by their *32
    # names, which the old pthread library has under the original names.
    LDFLAGS += -Wl,--defsym,_clock_gettime32=_clock_gettime
    LDFLAGS += -Wl,--defsym,_pthread_cond_timedwait32=_pthread_cond_timedwait
    OBJDIR := objs.win32
    CC := i686-w64-mingw32-gcc
    LIBUSB_LIBS := $(LIBUSB_DIR)/MinGW32/static/libusb-1.0.a
endif
ifneq (,$(filter $(TARGET_OS),Windows_NT Windows win win32 win64))
    HOSTSMASH_PROG := $(HOSTSMASH_PROG).exe
    HSNET_PROG := $(HSNET_PROG).exe
    CRCIT_PROG := $(CRCIT_PROG).exe
endif

# Linux
ifeq ($(TARGET_OS),Linux)
    CFLAGS += -DLINUX
    UNAME_M := $(shell uname -m)
    OBJDIR := objs.$(UNAME_M)
    HSNET_SRCS += netif_linux.c
    USB_HDR := /usr/include/usb.h
    ifeq (,$(wildcard /usr/include/sys/capability.h))
    $(error sys/capability.h missing - need libcap-devel or libcap-dev)
    endif
endif

# MacOS
ifeq ($(TARGET_OS),Darwin)
#   CFLAGS += -DOSX -target x86_64-apple-macos10.12
    CFLAGS += -DOSX #-lxml2 -I/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr/include/libxml2
    OBJDIR := objs.mac
    HSNET_SRCS += netif_macos_bpf.c
    ifneq (,$(MAC_ARCH))
        # Cross-build for another macOS architecture
        MAC_ARCH_FLAGS := -arch $(MAC_ARCH) -mmacosx-version-min=11.0
        CFLAGS  += $(MAC_ARCH_FLAGS)
        LDFLAGS += $(MAC_ARCH_FLAGS)
        OBJDIR  := objs.mac$(MAC_ARCH)

        # Homebrew's libusb only supports the host architecture, so a
        # static libusb for the target is built from source in $(OBJDIR).
        LIBUSB_MAC_VER   := 1.0.30
        LIBUSB_MAC_SRC   := libusb-$(LIBUSB_MAC_VER)
        LIBUSB_MAC_TAR   := $(LIBUSB_MAC_SRC).tar.bz2
        LIBUSB_MAC_URL   := https://github.com/libusb/libusb/releases/download/v$(LIBUSB_MAC_VER)/$(LIBUSB_MAC_TAR)
        LIBUSB_MAC_DIR   := $(OBJDIR)/libusb
        LIBUSB_MAC_LIB   := $(LIBUSB_MAC_DIR)/lib/libusb-1.0.a
        LIBUSB_HDR       := $(LIBUSB_MAC_DIR)/include/libusb-1.0/libusb.h
    endif
endif

#CFLAGS += -fanalyzer

# libusb-1.0 provides DFU support for hostsmash --fwwrite
ifneq (,$(MAC_ARCH))
    LIBUSB_CFLAGS := -I$(dir $(LIBUSB_HDR))
    LIBUSB_LIBS   := $(LIBUSB_MAC_LIB) -lobjc -framework IOKit \
                     -framework CoreFoundation -framework Security
else ifeq (,$(filter $(TARGET_OS),Windows_NT Windows win win32 win64))
    LIBUSB_CFLAGS := $(shell pkg-config --cflags libusb-1.0 2>/dev/null)
    LIBUSB_LIBS   := $(shell pkg-config --libs libusb-1.0 2>/dev/null)
endif
ifeq ($(TARGET_OS)$(MAC_ARCH),Darwin)
ifeq (,$(LIBUSB_LIBS))
    # Homebrew libusb without pkg-config
    LIBUSB_PREFIX := $(shell brew --prefix libusb 2>/dev/null)
    ifneq (,$(wildcard $(LIBUSB_PREFIX)/include/libusb-1.0/libusb.h))
        LIBUSB_CFLAGS := -I$(LIBUSB_PREFIX)/include/libusb-1.0
        LIBUSB_LIBS   := -L$(LIBUSB_PREFIX)/lib -lusb-1.0
    endif
endif
endif
ifneq (,$(LIBUSB_LIBS))
    CFLAGS += -DHAVE_LIBUSB $(LIBUSB_CFLAGS)
    HOSTSMASH_LIBS := $(LIBUSB_LIBS)
else
    $(info libusb-1.0 not found: hostsmash --fwwrite (DFU) will be disabled)
    ifeq ($(TARGET_OS),Darwin)
        $(info To enable it on macOS, install Homebrew (https://brew.sh), then run:)
        $(info $()    brew install libusb pkg-config)
        $(info $()    make clean; make)
        $(info If you use MacPorts instead:  sudo port install libusb pkgconfig)
    else ifeq ($(TARGET_OS),Linux)
        $(info To enable it, install the libusb-1.0 development package, then)
        $(info rebuild with "make clean; make":)
        $(info $()    Fedora:          sudo dnf install libusb1-devel)
        $(info $()    Debian/Raspbian: sudo apt-get install libusb-1.0-0-dev pkg-config)
    endif
endif

HOSTSMASH_OPROG := $(OBJDIR)/$(HOSTSMASH_PROG)
HSNET_OPROG := $(OBJDIR)/$(HSNET_PROG)
CRCIT_OPROG := $(OBJDIR)/$(CRCIT_PROG)

ifeq ($(TARGET_OS),Linux)
$(HSNET_OPROG):: LDFLAGS += -lcap
endif

#ifneq ($(TARGET_OS),$(OS))
#    $(info HOST=$(OS) TARGET=$(TARGET_OS))
#endif

# If verbose is specified with no other targets, then build everything
ifeq ($(MAKECMDGOALS),verbose)
verbose: all
endif
ifeq (,$(filter verbose timed, $(MAKECMDGOALS)))
QUIET   := @
else
QUIET   :=
endif

# Create a convenience symlink to the program in the current directory.
# This is skipped for a macOS cross-build, since the name would collide
# with that of the native build.
ifeq (,$(MAC_ARCH))
LINK_PROG = @rm -f $(notdir $@); ln -s $@
endif

nativeprog: $(HOSTSMASH_OPROG) $(HSNET_OPROG) $(CRCIT_OPROG)
	@:

all: $(HOSTSMASH_OPROG) $(HSNET_OPROG) $(CRCIT_OPROG) win32 win64
	@:

win32:
	$(MAKE) --no-print-directory TARGET_OS=win32
macarm64:
	$(MAKE) --no-print-directory TARGET_OS=macarm64
win win64:
	$(MAKE) --no-print-directory TARGET_OS=win64

define DEPEND_SRC
# The following line creates a rule for an object file to depend on a
# given source file.
$(patsubst %,$(2)/%,$(filter-out $(2)/%,$(basename $(notdir $(1))).o)) $(filter $(2)/%,$(basename $(1)).o): $(1)
# The following line adds that object to macro containing the list of objects
$(3) += $(patsubst %,$(2)/%,$(filter-out $(2)/%,$(basename $(notdir $(1))).o))
endef

$(foreach SRCFILE,$(HOSTSMASH_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),HOSTSMASH_OBJS)))
$(foreach SRCFILE,$(HSNET_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),HSNET_OBJS)))
$(foreach SRCFILE,$(CRCIT_SRCS),$(eval $(call DEPEND_SRC,$(SRCFILE),$(OBJDIR),CRCIT_OBJS)))

$(OBJDIR)/netif_windows.o: | $(NPCAP_HDR)
$(OBJDIR)/hostsmash_dfu.o: | $(LIBUSB_HDR)

$(HOSTSMASH_OBJS) $(HSNET_OBJS) $(CRCIT_OBJS): Makefile ../fw/version.h ../fw/smash_cmd.h ../fw/crc32.h ../amiga/host_cmd.h hostsmash.h hostsmash_net.h hostsmash_netif.h hostsmash_dfu.h hostsmash_windrv.h
$(OBJDIR)/hostsmash.o: | $(USB_HDR) $(NPCAP_HDR)
$(OBJDIR)/version.o: $(filter-out $(OBJDIR)/version.o,$(HOSTSMASH_OBJS) $(HSNET_OBJS)) Makefile

$(HOSTSMASH_OPROG): $(HOSTSMASH_OBJS)
	@echo Building $@
	$(QUIET)$(CC) -o $@ $(HOSTSMASH_OBJS) $(LDFLAGS) $(HOSTSMASH_LIBS)
	$(LINK_PROG)

$(HSNET_OPROG): $(HSNET_OBJS)
	@echo Building $@
	$(QUIET)$(CC) -o $@ $(HSNET_OBJS) $(LDFLAGS)
	$(LINK_PROG)

$(CRCIT_OPROG): $(CRCIT_OBJS)
	@echo Building $@
	$(QUIET)$(CC) -o $@ $(CRCIT_OBJS) $(LDFLAGS)
	$(LINK_PROG)

$(sort $(HOSTSMASH_OBJS) $(HSNET_OBJS) $(CRCIT_OBJS)): Makefile | $(OBJDIR)
	@echo Building $@
	$(QUIET)$(CC) $(CFLAGS) -c $(filter %.c,$^) -o $@

$(OBJDIR):
	@echo Creating $@
	$(QUIET)mkdir $@

$(USB_HDR):
	@echo "You must install the libusb development package"
	@echo "On Fedora:   dnf install libusb-devel"
	@echo "On Raspbian: apt-get install libusb-dev"
	exit 1

$(NPCAP_HDR):
	@echo Getting the Windows Npcap SDK
	wget https://npcap.com/dist/$(NPCAP_SDK_ZIP)
	unzip npcap-sdk-*.zip -d $(NPCAP_SDK_DIR)


ifneq (,$(MAC_ARCH))
$(HOSTSMASH_OPROG): $(LIBUSB_MAC_LIB)
$(LIBUSB_MAC_LIB): $(LIBUSB_HDR)

$(LIBUSB_MAC_TAR):
	@echo Getting libusb source
	curl -fL -o $@ $(LIBUSB_MAC_URL)

$(LIBUSB_HDR): | $(LIBUSB_MAC_TAR) $(OBJDIR)
	@echo Building libusb for macOS $(MAC_ARCH)
	$(QUIET)rm -rf $(OBJDIR)/$(LIBUSB_MAC_SRC)
	$(QUIET)tar -xjf $(LIBUSB_MAC_TAR) -C $(OBJDIR)
	$(QUIET)cd $(OBJDIR)/$(LIBUSB_MAC_SRC) && \
	    ./configure --host=aarch64-apple-darwin --prefix=$(CURDIR)/$(LIBUSB_MAC_DIR) \
	                --enable-static --disable-shared \
	                CC=$(CC) CFLAGS="-O2 $(MAC_ARCH_FLAGS)" \
	                LDFLAGS="$(MAC_ARCH_FLAGS)" > configure.log 2>&1 && \
	    $(MAKE) install > build.log 2>&1
else
$(LIBUSB_REL_FILE):
	@echo Getting Windows libusb
	wget https://github.com/libusb/libusb/releases/download/$(LIBUSB_REL)

$(LIBUSB_HDR): | $(LIBUSB_REL_FILE)
	@echo Extracting Windows libusb
	@mkdir -p $(LIBUSB_DIR)
	@-(cd $(LIBUSB_DIR); 7z x ../$(LIBUSB_REL_FILE))
endif

clean:
	@echo Cleaning
	$(QUIET)rm -rf $(HOSTSMASH_OPROG) $(HSNET_OPROG) $(CRCIT_OPROG) $(OBJDIR)

clean-all: clean
	@$(MAKE) TARGET_OS=win32 clean
	@$(MAKE) TARGET_OS=win64 clean

verbose:

.PHONY: all clean clean-all verbose nativeprog win win32 win64 macarm64
