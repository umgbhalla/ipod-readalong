# Emulator-only bring-up variant of the NanoApps disk bootstrap.
# Builds against an existing NanoApps checkout; never flash this artifact.
NANOAPPS ?= /Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps
SDK := $(NANOAPPS)/sdk
CC := arm-none-eabi-gcc
OBJCOPY := arm-none-eabi-objcopy
PYTHON ?= python3

CFLAGS := -mcpu=cortex-a8 -mthumb -mfloat-abi=soft -mfpu=neon \
          -fno-pic -fno-builtin -ffreestanding -nostdlib -fno-jump-tables \
          -fno-common -fno-exceptions -Os -Wall -Wextra -fdata-sections \
          -ffunction-sections -fno-strict-aliasing \
          -I$(SDK) -I$(SDK)/freestanding -DHB_RELOC_BOOT_ONLY -mword-relocations
LDFLAGS := $(CFLAGS) -nostdlib -Wl,--gc-sections -Wl,--build-id=none \
           -Wl,-q -Wl,-e,payload_entry -Wl,-Ttext,0
SRCS := bootstrap.c \
        $(SDK)/hb_fs.c $(SDK)/hb_heap.c $(SDK)/hb_trace.c $(SDK)/hb_shared.c \
        $(SDK)/hb_silver_uitask.c $(SDK)/hb_reloc.c $(SDK)/hb_reloc_file.c

all: build/bringup_bootstrap.hbapp

build:
	@mkdir -p build

build/bringup_bootstrap.reloc.elf: bootstrap.c $(SRCS) | build
	$(CC) $(CFLAGS) -Wl,--gc-sections -Wl,--build-id=none \
	  -Wl,-q -Wl,-e,payload_entry -Wl,-Ttext,0 -o $@ $(SRCS)

build/bringup_bootstrap.hbapp: build/bringup_bootstrap.reloc.elf
	$(PYTHON) $(NANOAPPS)/tools/mkrelocapp.py $< $@ payload_entry

clean:
	rm -rf build
