# Build BootMgr.efi (x86_64) with gnu-efi.
#   Arch:   pacman -S gnu-efi
#   Debian: apt install gnu-efi
ARCH     := x86_64
INCDIR   := $(firstword $(wildcard /usr/include/efi))
LIBDIR   := $(firstword $(foreach d,/usr/lib /usr/lib64 /usr/lib/x86_64-linux-gnu,$(if $(wildcard $(d)/libgnuefi.a),$(d))))
LDS      := $(firstword $(wildcard $(LIBDIR)/elf_$(ARCH)_efi.lds $(LIBDIR)/gnuefi/elf_$(ARCH)_efi.lds))
CRT0     := $(firstword $(wildcard $(LIBDIR)/crt0-efi-$(ARCH).o $(LIBDIR)/gnuefi/crt0-efi-$(ARCH).o))

CFLAGS   := -std=gnu17 -I$(INCDIR) -I$(INCDIR)/$(ARCH) -I$(INCDIR)/protocol \
            -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
            -fpic -ffreestanding -fno-stack-protector -fno-stack-check -fshort-wchar \
            -mno-red-zone -maccumulate-outgoing-args -fno-strict-aliasing -DEFI_FUNCTION_WRAPPER
LDFLAGS  := -nostdlib -znocombreloc -shared -Bsymbolic -T $(LDS) $(CRT0)

all: BootMgr.efi

build/BootMgr.o: src/BootMgr.c
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

build/BootMgr.so: build/BootMgr.o
	$(LD) $(LDFLAGS) $< -o $@ -L$(LIBDIR) -lgnuefi -lefi

BootMgr.efi: build/BootMgr.so
	objcopy -j .text -j .sdata -j .data -j .rodata -j .dynamic -j .dynsym -j .rel \
	        -j .rela -j .rel.* -j .rela.* -j .reloc --target efi-app-$(ARCH) $< $@

clean:
	rm -rf build BootMgr.efi

.PHONY: all clean
