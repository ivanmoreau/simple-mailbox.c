# Override on the command line, e.g.:
#   make TARGET=x86_64-freebsd
#   make TARGET=aarch64-linux-musl
TARGET ?=

ZIG_TARGET_FLAG := $(if $(TARGET),-target $(TARGET),)
CC              := zig cc $(ZIG_TARGET_FLAG)
AR              := zig ar
CFLAGS          := -std=c11 -Wall -Wextra -O2 -Ivendor -Ivendor/bearssl/inc
LDFLAGS         :=

SUFFIX          := $(if $(TARGET),-$(TARGET),)
BIN             := simple-mailbox$(SUFFIX)
SRC             := simple-mailbox.c
OBJ             := $(SRC:.c=$(SUFFIX).o)

BEARSSL_DIR     := vendor/bearssl
BEARSSL_BUILD   := build$(SUFFIX)
BEARSSL_LIB     := $(BEARSSL_DIR)/$(BEARSSL_BUILD)/libbearssl.a

.PHONY: all clean distclean bearssl

all: $(BIN)

$(BIN): $(OBJ) $(BEARSSL_LIB)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(BEARSSL_LIB)

$(OBJ): $(SRC) $(BEARSSL_LIB)
	$(CC) $(CFLAGS) -c -o $@ $(SRC)

bearssl: $(BEARSSL_LIB)

$(BEARSSL_LIB):
	$(MAKE) -C $(BEARSSL_DIR) CC="$(CC)" AR="$(AR)" BUILD=$(BEARSSL_BUILD) lib

clean:
	rm -f simple-mailbox simple-mailbox-* *.o

distclean: clean
	rm -rf $(BEARSSL_DIR)/build $(BEARSSL_DIR)/build-*
