# The HOME Menu forwarder's program, an hbloader that starts the NRO its config names (main.c): $(OUT)/hbl.nso,
# hbl.npdm and default.nacp, which forwarder.cpp packs. Makefile.switch passes the folders and the launcher's name,
# author and version. devkitPro only.
DEVKITPRO ?= /opt/devkitpro

CC     := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
TOOLS  := $(DEVKITPRO)/tools/bin
OUT    ?= ../build_switch/romfs/fwd
OBJDIR ?= ../build_switch/fwd

# The config folder is in main.c: MSYS2 mangles -D arguments that start with a slash.
NAME    ?= ARMSX2-nx
AUTHOR  ?= PalindromicBreadLoaf & naga
VERSION ?= 1.0.1
LTOFLAGS := -flto=auto -fuse-linker-plugin

CFLAGS := -specs=$(DEVKITPRO)/libnx/switch.specs \
          -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft \
          -fPIE -O3 -DNDEBUG -Wall -Wextra -ffunction-sections -fdata-sections -fno-ident $(LTOFLAGS) \
          -ffile-prefix-map=$(CURDIR)=. -fmacro-prefix-map=$(CURDIR)=. \
          -I$(DEVKITPRO)/libnx/include \
          -D__SWITCH__ -DVERSION='"$(VERSION)"'
LDFLAGS := -L$(DEVKITPRO)/libnx/lib -lnx $(LTOFLAGS) -Wl,--gc-sections -Wl,--build-id=none -Wl,--wrap,exit

# Rebuilt when the name, author or version changes.
IDENTITY := $(OBJDIR)/identity
ifneq ($(file < $(IDENTITY)),$(NAME)|$(AUTHOR)|$(VERSION))
$(shell mkdir -p "$(OBJDIR)")
$(file > $(IDENTITY),$(NAME)|$(AUTHOR)|$(VERSION))
endif

all: $(OUT)/hbl.nso $(OUT)/hbl.npdm $(OUT)/default.nacp

$(OBJDIR)/hbl.elf: main.c trampoline.s Makefile $(IDENTITY)
	$(CC) main.c trampoline.s -o $@ $(CFLAGS) $(LDFLAGS)

$(OUT)/hbl.nso: $(OBJDIR)/hbl.elf | $(OUT)
	$(TOOLS)/elf2nso $< $@

$(OUT)/hbl.npdm: hbl.json | $(OUT)
	$(TOOLS)/npdmtool $< $@

$(OUT)/default.nacp: Makefile $(IDENTITY) | $(OUT)
	$(TOOLS)/nacptool --create "$(NAME)" "$(AUTHOR)" "$(VERSION)" $@

$(OUT):
	@mkdir -p $(OUT)

clean:
	@rm -rf $(OBJDIR) $(OUT)

.PHONY: all clean
