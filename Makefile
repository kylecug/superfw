
VERSION_WORD := 0x00000018
# Fork name and revision, shown after the upstream version (upstream 0.24 -> "0.24 Long v52"). Display only.
CUSTOM_NAME := Long
CUSTOM_VERSION ?= 52
# Languages built in (English + these): the others cost ~35KB of EWRAM. Use SFW_LANGS= (empty) for all of them.
SFW_LANGS ?= zh
export SFW_LANGS
VERSION_SLUG_WORD := $(shell git rev-parse --short=8 HEAD || echo FFFFFFFF)

PREFIX		:= arm-none-eabi-
CC		:= $(PREFIX)gcc
CXX		:= $(PREFIX)g++
OBJDUMP		:= $(PREFIX)objdump
OBJCOPY		:= $(PREFIX)objcopy

COMPRESSION_RATIO ?= 4

GLOBAL_DEFINES = -D__GBA__
# EMU_SD=1: test build for the patched mGBA in tools/emu (block device port instead of the SD bus)
ifeq ($(EMU_SD),1)
  GLOBAL_DEFINES += -DEMU_SD
endif

# BOARD can be "sd", "lite", "chis"
BOARD ?= sd

ifeq ($(BOARD),lite)
  GLOBAL_DEFINES += -DSUPERCARD_LITE_IO
  COMPRESS_FIRMWARE = 1
  MAXFSIZE = 496
  FWFLAVOUR = "Lite"
else ifeq ($(BOARD),sd)
  GLOBAL_DEFINES += -DSUPERCARD_FLASH_ADDRPERM
  BUNDLE_GBC_EMULATOR = 1
  COMPRESS_FIRMWARE = 1
  MAXFSIZE = 512
  FWFLAVOUR = "SD"
else ifeq ($(BOARD),chis)
  GLOBAL_DEFINES += -DSUPPORT_NORGAMES -DSUPERCHIS_IO -DFONTS_EXT -DBUNDLE_FONT10
  # Second (smaller) font, compressed, picked in the settings (see rom_boot.S)
  BIFONTFILES = res/fonts-ext-10px.pack.comp res/gbk2uni.bin.comp
  BUNDLE_GBC_EMULATOR = 1
  BUNDLE_OTHER_EMULATORS = 1
  # Can't be over 2MiB (hardlimit)
  MAXFSIZE = 2048
  FWFLAVOUR = "Chis"
else
  $(error No valid board specified in BOARD)
endif

FWBINFILES=firmware.ewram.gba res/patches.db res/fonts.pack

ifeq ($(ENABLE_DISK_LOGGING),1)
  PAYLOADFLAGS += -DENABLE_DISK_LOGGING
endif
ifeq ($(ENABLE_EMU_LOGGING),1)
  PAYLOADFLAGS += -DENABLE_EMU_LOGGING
endif
ifeq ($(ENABLE_UART_LOGGING),1)
  PAYLOADFLAGS += -DENABLE_UART_LOGGING
endif

ifeq ($(COMPRESS_FIRMWARE),1)
  GLOBAL_DEFINES += -DCOMPRESS_FONTS -DCOMPRESS_PATCHES -DCOMPRESS_FIRMWARE
  FWBINFILES := $(addsuffix .comp,$(FWBINFILES))
endif

ifeq ($(BUNDLE_GBC_EMULATOR),1)
  GLOBAL_DEFINES += -DBUNDLE_GBC_EMULATOR
  BIEMUFILES += emu/jagoombacolor_v0.5.gba.comp
endif

ifeq ($(BUNDLE_OTHER_EMULATORS),1)
  GLOBAL_DEFINES += -DBUNDLE_OTHER_EMULATOR
  BIEMUFILES += emu/pocketnes_20130701.gba.comp \
                emu/wasabigba_v0.2.6.gba.comp \
                emu/NGPGBA_v0.6.0.gba.comp \
                emu/pceadvance-v7.5-scptch.gba.comp \
                emu/smsadvance-v2.5-scptch.gba.comp
endif

BASEFLAGS=$(GLOBAL_DEFINES) -mcpu=arm7tdmi -mtune=arm7tdmi

CFLAGS=-O2 -ggdb \
       $(BASEFLAGS) $(PAYLOADFLAGS) \
       -DFW_MAX_SIZE_KB=$(MAXFSIZE) -DFW_FLAVOUR="\"$(FWFLAVOUR)\"" \
       -DSC_FAST_ROM_MIRROR="use_fast_mirror()" \
       -DSD_PREERASE_BLOCKS_WRITE \
       -DVERSION_WORD="$(VERSION_WORD)" \
       -DVERSION_SLUG_WORD="0x$(VERSION_SLUG_WORD)" \
       -DCUSTOM_VERSION=$(CUSTOM_VERSION) -DCUSTOM_NAME="\"$(CUSTOM_NAME)\"" \
       -Wall -Isrc -I. -mthumb -flto -flto-partition=none \
       -fno-ipa-ra
# -fno-ipa-ra: added together with the rounded UI / V-blank key capture (commit 568d275) with no
# reason written down. It stops GCC from using what it knows about a callee's register use, which
# works around code that clobbers registers behind the compiler's back (asm, IRQ paths). Removing it
# needs a test on the hardware: keep it until the cause is found.


INGAME_CFLAGS=-Os -ggdb \
              $(BASEFLAGS) \
              -DNO_SUPERCARD_INIT \
              -DSD_PREERASE_BLOCKS_WRITE \
              -Wall -Isrc -I. \
              -mthumb -flto

DLDI_CFLAGS=-Os -ggdb \
            $(BASEFLAGS) -DSDDRV_TIMEOUT_MULT=2 \
            -DSD_PREERASE_BLOCKS_WRITE \
            -Wall -Isrc -I. \
            -mthumb -flto -fPIC

DIRECTSAVE_CFLAGS=-Os -ggdb \
                 $(BASEFLAGS) -DSDDRV_TIMEOUT_MULT=16 \
                 -DNO_SUPERCARD_INIT \
                 -Wall -Isrc -I. \
                 -marm -flto -fPIC

FATFSFILES=fatfs/diskio.c \
           fatfs/ff.c \
           fatfs/ffsystem.c \
           fatfs/ffunicode.c

DLDIFILES=src/dldi.S \
          src/dldi_driver.c \
          src/crc.c \
          src/supercard_io.S \
          src/supercard_driver.c

DIRECTSAVEFILES=src/directsaver.S \
                src/directsave_emu.c \
                src/crc.c \
                src/supercard_driver.c

MENUFILES=src/ingame.S \
          src/ingame_menu.c \
          src/txtview.c \
          src/imgutil.c \
          src/cimpl.c \
          src/fonts/font_render.c \
          src/save.c \
          src/util.c \
          src/utf_util.c \
          src/fileutil.c \
          src/crc.c \
          src/nanoprintf.c \
          src/supercard_io.S \
          src/supercard_driver.c \
          ${FATFSFILES}

INFILES=src/gba_ewram_crt0.S \
        src/main.c \
        src/log.c \
        src/cimpl.c \
        src/settings.c \
        src/loader.c \
        src/save.c \
        src/patchengine.c \
        src/patcher.c \
        src/patches.S \
        src/menu.c \
        src/tileui.c \
        src/txtview.c \
        src/imgutil.c \
        src/txtchap.c \
        src/tjpgd/tjpgd.c \
        src/recent.c \
        src/cheats.c \
        src/flash.c \
        src/sha256.c \
        src/misc.c \
        src/util.c \
        src/utf_util.c \
        src/emu.c \
        src/fileutil.c \
        src/asmutil.S \
        src/gbahw.c \
        src/virtfs.c \
        src/flash_mgr.c \
        src/binassets.S \
        src/crc.c \
        src/nds_loader.c \
        src/dldi_patcher.c \
        src/supercard_driver.c \
        src/supercard_io.S \
        src/heapsort.c \
        src/nanoprintf.c \
        src/fonts/font_render.c \
        ${FATFSFILES}

all:	$(FWBINFILES) $(BIEMUFILES) $(BIFONTFILES) directsave.payload ingame_trampoline.payload
	# Wrap the firmware around a ROM->EWRAM loader
	$(CC) $(CFLAGS) -o firmware.elf rom_boot.S -T ldscripts/gba_romboot.ld -nostartfiles -nostdlib -Wl,--defsym,MAX_FLASH_SIZE=$(MAXFSIZE)K
	$(OBJCOPY) --output-target=binary firmware.elf superfw.gba
	# Fix the header/checksum.
	./tools/fw-fixer.py superfw.gba

firmware.ewram.gba: $(INFILES) ingamemenu.payload.comp ingamemenu.head superfw.dldi.payload directsave.payload ingame_trampoline.payload src/autogen/sighash.h src/autogen/messages_data.h ldscripts/gba_ewram.ld.i
	# Build the actual firmware image
	$(CC) $(CFLAGS) -o firmware.ewram.elf $(INFILES) -T ldscripts/gba_ewram.ld.i -nostartfiles -Wl,-Map=firmware.ewram.map -Wl,--print-memory-usage -fno-builtin
	$(OBJCOPY) --output-target=binary firmware.ewram.elf firmware.ewram.gba

superfw.dldi.payload:	$(DLDIFILES)
	# Build in-game menu
	$(CC) $(DLDI_CFLAGS) -o superfw.dldi.elf $(DLDIFILES) -T ldscripts/gba_dldi.ld \
			-nostartfiles -fno-builtin -Wl,-Map=superfw.dldi.map -Wl,--print-memory-usage
	$(OBJCOPY) --output-target=binary superfw.dldi.elf superfw.dldi.payload

directsave.payload:	$(DIRECTSAVEFILES)
	$(CC) $(DIRECTSAVE_CFLAGS) -o directsave.elf $(DIRECTSAVEFILES) -T ldscripts/gba_directsave.ld \
			-nostartfiles -fno-builtin -Wl,-Map=directsave.map -Wl,--print-memory-usage
	$(OBJCOPY) --output-target=binary directsave.elf directsave.payload

ingamemenu.payload:	$(MENUFILES) src/autogen/menu_messages.h
	# Build in-game menu
	$(CC) $(INGAME_CFLAGS) -o ingamemenu.elf $(MENUFILES) -T ldscripts/gba_ingame.ld \
			-nostartfiles -fno-builtin -Wl,-Map=firmware.ingame.map -Wl,--print-memory-usage
	$(OBJCOPY) --output-target=binary ingamemenu.elf ingamemenu.payload

# The in-game menu is stored compressed; its first bytes (header with menu_rsize) also uncompressed
ingamemenu.payload.comp:	ingamemenu.payload apultra.elf
	./apultra.elf $< $@

ingamemenu.head:	ingamemenu.payload
	head -c 256 $< > $@

ingame_trampoline.payload:	src/ingame_trampoline.S
	$(CC) $(BASEFLAGS) -nostartfiles -T ldscripts/gba_ingametramp.ld -o ingame_trampoline.elf src/ingame_trampoline.S
	$(OBJCOPY) --output-target=binary ingame_trampoline.elf ingame_trampoline.payload

src/autogen/messages_data.h:	res/messages.py
	mkdir -p src/autogen/ && ./res/messages.py h main > $@

src/autogen/menu_messages.h:	res/messages.py
	mkdir -p src/autogen/ && ./res/messages.py h menu > $@

src/autogen/sighash.h:	src/save_signatures.h
	mkdir -p src/autogen/ && ./tools/gensighash.py $< --max-ops=1 > $@

firmware.ewram.gba.comp:	firmware.ewram.gba ./upkr.elf
	./upkr.elf -l $(COMPRESSION_RATIO) $< $@

%.gba.comp:	%.gba.bin ./upkr.elf
	./upkr.elf -l $(COMPRESSION_RATIO) $< $@

%.db.comp:	%.db ./upkr.elf
	./upkr.elf -l $(COMPRESSION_RATIO) $< $@

%.pack.comp:	%.pack apultra.elf
	./apultra.elf $< $@

# GBK -> Unicode table of the text reader
res/gbk2uni.bin:	tools/gbk-table.py
	./tools/gbk-table.py $@

res/gbk2uni.bin.comp:	res/gbk2uni.bin apultra.elf
	./apultra.elf $< $@

%.ld.i:	%.ld
	cpp $< -o $@

apultra.elf:	tools/apultra.cc
	g++ -std=c++20 -O3 $< -o $@

upkr.elf:	tools/upkr.cc
	g++ -o $@ $< -O3 -ffast-math

clean:
	rm -f ldscripts/*.i *.gba *.elf *.payload *.head *.map res/*.comp res/gbk2uni.bin emu/*.comp *.comp src/autogen/*

