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
SRCS            := simple-mailbox.c src/arena.c
OBJS            := $(SRCS:%.c=%$(SUFFIX).o)

BEARSSL_DIR     := vendor/bearssl
BEARSSL_BUILD   := build$(SUFFIX)
BEARSSL_LIB     := $(BEARSSL_DIR)/$(BEARSSL_BUILD)/libbearssl.a

.PHONY: all clean distclean bearssl

all: $(BIN) compile_commands.json

$(BIN): $(OBJS) $(BEARSSL_LIB)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(BEARSSL_LIB)

%$(SUFFIX).o: %.c $(BEARSSL_LIB)
	$(CC) $(CFLAGS) -c -o $@ $<

bearssl: $(BEARSSL_LIB)

$(BEARSSL_LIB):
	$(MAKE) -C $(BEARSSL_DIR) CC="$(CC)" AR="$(AR)" BUILD=$(BEARSSL_BUILD) lib

# Emits a compile_commands.json so clangd resolves includes correctly
# from any subdirectory (clangd's fallback cwd is per-file, which breaks
# relative -I paths set in .clangd).
compile_commands.json: Makefile
	@printf '[' > $@
	@i=0; for src in $(SRCS); do \
		[ $$i -gt 0 ] && printf ',' >> $@; \
		printf '\n  {"directory":"$(CURDIR)","file":"$(CURDIR)/%s","arguments":["clang","-std=c11","-Wall","-Wextra","-Ivendor","-Ivendor/bearssl/inc","-c","%s"]}' "$$src" "$$src" >> $@; \
		i=$$((i+1)); \
	done
	@printf '\n]\n' >> $@

clean:
	rm -f simple-mailbox simple-mailbox-* compile_commands.json
	find . -name '*.o' -not -path './vendor/*' -delete

distclean: clean
	rm -rf $(BEARSSL_DIR)/build $(BEARSSL_DIR)/build-*
