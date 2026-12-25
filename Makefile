ifndef PS5_PAYLOAD_SDK
$(error PS5_PAYLOAD_SDK is undefined)
endif
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
HB := $(PS5_PAYLOAD_SDK)/target/user/homebrew
discord-status.elf: main.c qrcodegen.c data.S page.html cacert.pem covers.ini
	$(CC) -O2 -Wall -Wextra -Werror -I$(HB)/include -o $@ main.c qrcodegen.c data.S -L$(HB)/lib -lcurl -lpsl -lssl -lcrypto -lzstd -lz -ljansson -lpthread
# Needs libcurl and jansson for the host: make test HOST_FLAGS="-I... -L..."
clean:
	rm -f discord-status.elf
