# Speedball 2 for the Uzebox (Mode 748, 128 KB SPI RAM)
#
#   make assets [DISK=speedball2.st] [AMIGA=Amiga.dmp] [SCALE=aspect|half] [SHEETS=dir]
#       # once: the graphics and game data from your ST disk image, the sound effects' samples from the
#       # remake's Resources/Amiga.dmp. Both are looked for in this folder by default; with no
#       # Amiga.dmp the game is silent
#   make                                     # -> _bin_/sb2748.uze, the game with its data packed in: copy it to the SD card
#   make assets ... FLASH_TOP=0xF000 && make STATS=1   # test build with timing statistics (emulator only)
#
# UZEBOX points at an Uzebox source tree (kernel/ and tools/packrom): ~/src/uzebox unless given.

UZEBOX    ?= $(HOME)/src/uzebox
DISK      ?= speedball2.st
AMIGA     ?= $(wildcard Amiga.dmp)
SCALE     ?= aspect
-include gen/rom_base.mk
ROM_BASE  ?= 0x7000
MASK_BASE  = $(shell printf '0x%X' $$(( $(ROM_BASE) - 256 )))   # the blitter's mask table, just below the blob
LINES     ?= 160
ifeq ($(STATS),1)
EXTRA += -DSB2_STATS
endif

TARGET = sb2748
MCU    = atmega644
CC     = avr-gcc
OUTDIR = _bin_
OBJDIR = _obj_
KERNEL_DIR = $(UZEBOX)/kernel
PACKROM    = $(UZEBOX)/tools/packrom/packrom

# size: a few code-size options (no linker relaxation: it shortens the cycle-counted kernel's calls too)
SIZE_FLAGS = -fno-tree-scev-cprop -fno-split-wide-types -mstrict-X
KERNEL_OPTIONS = -DVIDEO_MODE=748 -DINTRO_LOGO=0 -DSOUND_MIXER=MIXER_TYPE_INLINE -DNO_FADER=1
CFLAGS  = -mmcu=$(MCU) -Wall -gdwarf-2 -std=gnu99 -DF_CPU=28636360UL -Os -fsigned-char \
          -ffunction-sections -fdata-sections -fno-toplevel-reorder -mcall-prologues $(SIZE_FLAGS) $(KERNEL_OPTIONS) \
          -I"$(KERNEL_DIR)" -Isrc -Igen -include m74cfg.h -DKFM_LINES=$(LINES)U $(EXTRA)
ASMFLAGS = $(CFLAGS) -x assembler-with-cpp -Wa,-gdwarf2
LDFLAGS  = -mmcu=$(MCU) -Wl,-Map=$(OUTDIR)/$(TARGET).map -Wl,-gc-sections \
           -Wl,--section-start=.kfmrom=$(ROM_BASE) -Wl,--section-start=.kfbmask=$(MASK_BASE)

# the kernel's sound engine is not linked: src/snd.s has the per-line update_sound (on the inline
# mixer's cycle contract) and the few symbols the kernel's core refers to
KOBJS = uzeboxVideoEngineCore.o uzeboxCore.o uzeboxVideoEngine.o spiram.o bootlib.o
OBJS  = $(addprefix $(OBJDIR)/,$(KOBJS) main.o match.o kfb.o kfs.o snd.o snd_mix.o sndc.o sb2_rom.o sb2_data.o sb2_snd.o)
GEN   = gen/sb2_rom.h gen/sb2_rom.c gen/sb2_data.h gen/sb2_data.c gen/sb2_snd.h gen/sb2_snd.c

all: $(OUTDIR)/$(TARGET).uze size

assets:
	@$(if $(AMIGA),true,echo "No Amiga.dmp here (or AMIGA=): building without sound")
	python3 tools/sb2_build.py --disk "$(DISK)" --scale $(SCALE) $(if $(AMIGA),--amiga "$(AMIGA)") $(if $(SHEETS),--sheets $(SHEETS)) $(if $(FLASH_TOP),--flash-top $(FLASH_TOP))

$(GEN) build/SB2.DAT:
	@echo "Generated assets missing: run 'make assets DISK=...' first"; false

FLAGS_STAMP = $(OBJDIR)/flags.txt
$(FLAGS_STAMP): FORCE | $(OBJDIR)
	@echo '$(CFLAGS) | $(LDFLAGS)' | cmp -s - $@ || echo '$(CFLAGS) | $(LDFLAGS)' > $@
.PHONY: dat FORCE all assets size clean
FORCE:
$(OBJS): $(GEN) $(FLAGS_STAMP)

$(OBJDIR) $(OUTDIR):
	mkdir -p $@

$(OBJDIR)/%.o: $(KERNEL_DIR)/%.s src/m74cfg.h | $(OBJDIR)
	$(CC) $(ASMFLAGS) -c $< -o $@
$(OBJDIR)/%.o: $(KERNEL_DIR)/%.c src/m74cfg.h | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@
$(OBJDIR)/main.o: src/main.c src/match.h src/snd.h src/m74cfg.h | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@
$(OBJDIR)/match.o: src/match.c src/match.h src/snd.h src/m74cfg.h | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@
$(OBJDIR)/sndc.o: src/snd.c src/snd.h | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@
$(OBJDIR)/%.o: src/%.s | $(OBJDIR)
	$(CC) $(ASMFLAGS) -c $< -o $@
$(OBJDIR)/%.o: gen/%.c | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUTDIR)/$(TARGET).elf: $(OBJS) | $(OUTDIR)
	$(CC) $(LDFLAGS) $(OBJS) -o $@
$(OUTDIR)/$(TARGET).hex: $(OUTDIR)/$(TARGET).elf
	avr-objcopy -O ihex -R .eeprom $< $@
# The game's data goes inside the .uze (as KungFUze): packrom's header and program, padded with zeros
# to a whole 512-byte sector, then SB2.DAT. The bootloader flashes only the program (its size is in
# the header); the game opens its own SB2748.UZE and loads the data from the next whole sector.
# (A renamed .uze can't find itself: then the game loads a separate SB2.DAT: make dat.)
$(OUTDIR)/$(TARGET).uze: $(OUTDIR)/$(TARGET).hex build/SB2.DAT
	$(PACKROM) $< $@ gameinfo.properties
	n=$$(wc -c < $@); dd if=/dev/zero bs=1 count=$$(( (512 - n % 512) % 512 )) 2>/dev/null >> $@
	cat build/SB2.DAT >> $@
	rm -f $(OUTDIR)/SB2.DAT
	@echo "$@: $$(wc -c < $@) bytes (the program, then its data)"
dat: build/SB2.DAT | $(OUTDIR)
	cp $< $(OUTDIR)/SB2.DAT

size: $(OUTDIR)/$(TARGET).elf
	@avr-size -A $< | grep -E '^\.(text|data|bss|noinit|kfmrom) ' || true
	@echo "RAM tiles start after .noinit: $$(avr-nm $< | grep -i ' __heap_start' )"

clean:
	rm -rf $(OBJDIR) $(OUTDIR)
