# ngm-probe: research payload (read, write, call functions inside the game). Built in CI.
PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF := ngm-probe.elf
CFLAGS := -O2 -Wall

all: $(ELF)

$(ELF): probe.c
	$(CC) $(CFLAGS) -o $@ $^

clean:
	rm -f $(ELF)

.PHONY: all clean
