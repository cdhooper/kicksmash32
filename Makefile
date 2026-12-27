#
# Makefile to build KickSmash firmware, host software, and Amiga software
#

MAKE ?= make
MAKEFLAGS += --no-print-directory

ifeq (,$(VER))
VERSION := $(shell awk '/Version/{print $$2}' fw/version.c)
else
VERSION := $(VER)
endif

all: build-sw build-fw build-amiga build-romswitcher build-smasherfw build-smashdiag
clean: clean-sw clean-fw clean-amiga clean-romswitcher clean-smasherfw clean-smashdiag

build-fw build-amiga build-sw build-romswitcher build-smasherfw build-smashdiag:
	@echo
	@echo "* Building in $(@:build-%=%)"
	@$(MAKE) -C $(@:build-%=%) all

clean-sw clean-fw clean-amiga clean-romswitcher clean-smasherfw clean-smashdiag:
	@echo
	@echo "* Cleaning in $(@:clean-%=%)"
	@$(MAKE) -C $(@:clean-%=%) clean-all

build-smasherfw: build-fw

# ---------------------------------------------------------------

RELEASE_DIR := release/kicksmash_$(VERSION)
RELEASE_LHA := release/kicksmash_$(VERSION)_amiga.lha
RELEASE_ADF := release/kicksmash_$(VERSION).adf
RELEASE_ZIP := release/kicksmash_$(VERSION).zip

RELEASE_SUBDIR := $(patsubst release/%,%,$(RELEASE_DIR))
$(info RELEASE_SUBDIR = $(RELEASE_SUBDIR))

RELEASE_TARGETS :=
RELEASE_DIRS :=
define RELEASE_IT
ifneq (,$(wildcard $(1)))
RELEASE_TARGETS += $(RELEASE_DIR)/$(2)
RELEASE_DIRS += $(dir $(RELEASE_DIR)/$(2))
$(RELEASE_DIR)/$(2): $(1)
endif
endef
$(eval $(call RELEASE_IT,sw/objs.x86_64/hostsmash,sw/hostsmash.linux_x86_64))
$(eval $(call RELEASE_IT,sw/objs.x86_64/hostsmash_netif,sw/hostsmash_netif.linux_x86_64))
$(eval $(call RELEASE_IT,sw/objs.mac/hostsmash,sw/hostsmash.mac))
$(eval $(call RELEASE_IT,sw/objs.mac/hostsmash_netif,sw/hostsmash_netif.mac))
$(eval $(call RELEASE_IT,sw/objs.macarm63/hostsmash,sw/hostsmash.macarm64))
$(eval $(call RELEASE_IT,sw/objs.macarm64/hostsmash_netif,sw/hostsmash_netif.macarm64))
$(eval $(call RELEASE_IT,sw/objs.armv7l/hostsmash,sw/hostsmash.pi32))
$(eval $(call RELEASE_IT,sw/objs.armv7l/hostsmash_netif,sw/hostsmash_netif.pi32))
$(eval $(call RELEASE_IT,sw/objs.aarch64/hostsmash,sw/hostsmash.pi64))
$(eval $(call RELEASE_IT,sw/objs.aarch64/hostsmash_netif,sw/hostsmash_netif.pi64))
$(eval $(call RELEASE_IT,sw/objs.win32/hostsmash.exe,sw/hostsmash_win32.exe))
$(eval $(call RELEASE_IT,sw/objs.win32/hostsmash_netif.exe,sw/hostsmash_netif_win32.exe))
$(eval $(call RELEASE_IT,sw/objs.win64/hostsmash.exe,sw/hostsmash_win64.exe))
$(eval $(call RELEASE_IT,sw/objs.win64/hostsmash_netif.exe,sw/hostsmash_netif_win64.exe))
$(eval $(call RELEASE_IT,sw/wdikicksmash.bat,sw/wdikicksmash.bat))
$(eval $(call RELEASE_IT,fw/dfu.release,fw/dfu.bat))
$(eval $(call RELEASE_IT,fw/objs/fw.bin,fw/fw.bin))
$(eval $(call RELEASE_IT,fw/objs/fw.elf,fw/fw.elf))
$(eval $(call RELEASE_IT,fw/Makefile.release,fw/Makefile))
$(eval $(call RELEASE_IT,fw/.gdbinit,fw/.gdbinit))
$(eval $(call RELEASE_IT,amiga/smash,amiga/smash))
$(eval $(call RELEASE_IT,amiga/smashftp,amiga/smashftp))
$(eval $(call RELEASE_IT,amiga/smashfs,amiga/smashfs))
$(eval $(call RELEASE_IT,amiga/smashfsrom,amiga/smashfsrom))
$(eval $(call RELEASE_IT,amiga/smashfsrom_d,amiga/smashfsrom_d))
$(eval $(call RELEASE_IT,amiga/smashnet,amiga/smashnet))
$(eval $(call RELEASE_IT,amiga/smashnet.device,amiga/smashnet.device))
$(eval $(call RELEASE_IT,amiga/smashnet.netif,amiga/smashnet.netif))
$(eval $(call RELEASE_IT,amiga/smashtool,amiga/SmashTool))
$(eval $(call RELEASE_IT,amiga/SmashTool.info,amiga/SmashTool.info))
$(eval $(call RELEASE_IT,amiga/SmashTool_HiRes.info,amiga/SmashTool_HiRes.info))
$(eval $(call RELEASE_IT,amiga/romswitch,amiga/romswitch))
$(eval $(call RELEASE_IT,romswitcher/switcher.rom,amiga/switcher.rom))
$(eval $(call RELEASE_IT,romswitcher/switcher512.rom,amiga/switcher512.rom))
$(eval $(call RELEASE_IT,smashdiag/smashdiag.rom,smashdiag/smashdiag.rom))
$(eval $(call RELEASE_IT,smashdiag/smashdiag.lst,smashdiag/smashdiag.lst))
$(eval $(call RELEASE_IT,smashdiag/smashdecode.py,smashdiag/smashdecode.py))
$(eval $(call RELEASE_IT,smashdiag/smashrundiag.py,smashdiag/smashrundiag.py))
$(eval $(call RELEASE_IT,README.md,README.md))
$(eval $(call RELEASE_IT,LICENSE.md,LICENSE.md))
$(foreach DOC,$(wildcard doc/*.txt doc/*.md),$(eval $(call RELEASE_IT,$(DOC),$(DOC))))

RELEASE_DIRS := $(sort $(RELEASE_DIR) $(RELEASE_DIRS))

ifneq (,$(wildcard $(RELEASE_LHA))$(wildcard $(RELEASE_ZIP))$(wildcard $(RELEASE_ADF)))
release:
	@echo $(RELEASE_LHA), $(RELEASE_ZIP) or $(RELEASE_ADF) already exists
else
release: all
	@$(MAKE) do_release

do_release: populating $(RELEASE_TARGETS) $(RELEASE_LHA) $(RELEASE_ZIP) $(RELEASE_ADF)

# Files in the release amiga/ directory which are not put on the ADF
ADF_EXCLUDE := switcher512.rom smashfsrom smashfsrom_d

AMIGA_RELS := $(RELEASE_SUBDIR)/amiga/* \
	      $(RELEASE_SUBDIR)/README.md $(RELEASE_SUBDIR)/LICENSE.md
$(RELEASE_LHA): all populating $(RELEASE_TARGETS)
	@echo "* Building $@"
	@rm -f $@
	(cd release; lha -aq2 $(notdir $@) $(AMIGA_RELS))

$(RELEASE_ZIP): all populating $(RELEASE_TARGETS)
	@echo "* Building $@"
	@rm -f $@
	(cd release; zip -rq $(notdir $@) $(RELEASE_SUBDIR))

$(RELEASE_ADF): all populating $(RELEASE_TARGETS)
	@echo "* Building $@"
	@rm -f $@
	xdftool $@ format "kicksmash_$(VERSION)"
	for f in $(filter-out $(ADF_EXCLUDE:%=$(RELEASE_DIR)/amiga/%),$(wildcard $(RELEASE_DIR)/amiga/*)); do \
		xdftool $@ write "$$f" $$(basename "$$f"); \
	done
	xdftool $@ boot install

populating:
	@echo "* Populating $(RELEASE_DIR)"

$(RELEASE_TARGETS): | $(RELEASE_DIRS)
	cp -p $^ $@
endif
$(RELEASE_DIRS):
	mkdir -p $@

# Suppress make's built-in implicit rules for amiga binaries so they don't get
# rebuilt with the host compiler (cc) instead of the cross-compiler.
# These are built by the amiga sub-make via build-amiga.
amiga/smash amiga/smashftp amiga/romswitch: ;

.PHONY: build-sw build-fw build-amiga build-smasherfw build-smashdiag clean-sw clean-fw clean-smasherfw clean-amiga clean-smashdiag all clean release populating
