# Builds the NextGenM PS5 payload (nextgenm.elf) with the open-source
# ps5-payload-sdk: https://github.com/ps5-payload-dev/sdk
#
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#   make                 # baut nextgenm.elf
#   make test PS5_HOST=192.168.1.50   # schickt es an den Payload-Loader (Port 9021)
#
# Layout follows the SDK's samples/hello_world. Not yet built against a real
# SDK install or run on a console – see README.md.

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF := nextgenm.elf
CORE := ../../core
SRCS := main.c game_ps5.c game_queue.c game_bridge.c \
        $(CORE)/src/ngm_protocol.c $(CORE)/src/ngm_net.c $(CORE)/src/ngm_client.c \
        $(CORE)/src/ngm_serverlist.c $(CORE)/src/ngm_menu.c

CFLAGS := -std=gnu99 -O2 -Wall -Wno-unreachable-code-generic-assoc -I$(CORE)/include -D_DEFAULT_SOURCE -DNGM_PS5=1
LDLIBS :=

all: $(ELF)

$(ELF): $(SRCS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDLIBS)

clean:
	rm -f $(ELF)

test: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $^

.PHONY: all clean test
