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
TEST_BIN        := tests/test_runner$(SUFFIX)
SRCS            := simple-mailbox.c src/arena.c src/configuration.c src/mailbox.c src/smtp.c src/http.c
OBJS            := $(SRCS:%.c=%$(SUFFIX).o)

BEARSSL_DIR     := vendor/bearssl
BEARSSL_BUILD   := build$(SUFFIX)
BEARSSL_LIB     := $(BEARSSL_DIR)/$(BEARSSL_BUILD)/libbearssl.a

.PHONY: all clean distclean bearssl test

all: $(BIN) compile_commands.json

$(BIN): $(OBJS) $(BEARSSL_LIB)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(BEARSSL_LIB)

%$(SUFFIX).o: %.c $(BEARSSL_LIB)
	$(CC) $(CFLAGS) -c -o $@ $<

bearssl: $(BEARSSL_LIB)

$(BEARSSL_LIB):
	$(MAKE) -C $(BEARSSL_DIR) CC="$(CC)" AR="$(AR)" BUILD=$(BEARSSL_BUILD) lib

test: $(BIN) $(TEST_BIN)
	./$(TEST_BIN)

$(TEST_BIN): tests/all_tests.c tests/configuration_test.c tests/smtp_test.c tests/smtp_integration_test.c tests/framework.h src/smtp.c src/smtp.h src/mailbox.c src/mailbox.h src/configuration.c src/configuration.h src/context.h src/arena.c src/arena.h $(BEARSSL_LIB)
	$(CC) $(CFLAGS) -o $@ tests/all_tests.c src/smtp.c src/mailbox.c src/configuration.c src/arena.c $(BEARSSL_LIB)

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
	rm -f simple-mailbox simple-mailbox-* $(TEST_BIN) compile_commands.json
	rm -rf tests/simple-mailbox-test-* tests/configuration-test-*
	find . -name '*.o' -not -path './vendor/*' -delete

distclean: clean
	rm -rf $(BEARSSL_DIR)/build $(BEARSSL_DIR)/build-*
