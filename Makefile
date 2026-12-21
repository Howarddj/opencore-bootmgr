# Build BootMgr.efi (x86_64) with gnu-efi.
#   Arch:   pacman -S gnu-efi
#   Debian: apt install gnu-efi
ARCH     := x86_64
INCDIR   := $(firstword $(wildcard /usr/include/efi))
LIBDIR   := $(firstword $(foreach d,/usr/lib /usr/lib64 /usr/lib/x86_64-linux-gnu,$(if $(wildcard $(d)/libgnuefi.a),$(d))))
LDS      := $(firstword $(wildcard $(LIBDIR)/elf_$(ARCH)_efi.lds $(LIBDIR)/gnuefi/elf_$(ARCH)_efi.lds))
CRT0     := $(firstword $(wildcard $(LIBDIR)/crt0-efi-$(ARCH).o $(LIBDIR)/gnuefi/crt0-efi-$(ARCH).o))

CFLAGS   := $(EXTRA) -std=gnu17 -I$(INCDIR) -I$(INCDIR)/$(ARCH) -I$(INCDIR)/protocol \
            -Os -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-pointer-sign -Wno-misleading-indentation \
            -fpic -ffreestanding -fno-stack-protector -fno-stack-check -fshort-wchar \
            -mno-red-zone -maccumulate-outgoing-args -fno-strict-aliasing -DGNU_EFI_USE_MS_ABI
LDFLAGS  := -nostdlib -znocombreloc -shared -Bsymbolic -T $(LDS) $(CRT0)

all: BootMgr.efi

OBJS := build/BootMgr.o build/gui.o

build/%.o: src/%.c src/ui.h src/font.h src/icons.h
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

build/BootMgr.so: $(OBJS)
	$(LD) $(LDFLAGS) $(OBJS) -o $@ -L$(LIBDIR) -lgnuefi -lefi

BootMgr.efi: build/BootMgr.so
	objcopy -j .text -j .sdata -j .data -j .rodata -j .dynamic -j .dynsym -j .rel \
	        -j .rela -j .rel.* -j .rela.* -j .reloc --target efi-app-$(ARCH) --subsystem=10 $< $@

clean:
	rm -rf build BootMgr.efi

.PHONY: all clean
