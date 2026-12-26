CC      ?= cc
CFLAGS  ?= -O2 -Wall
CPPFLAGS += -D_GNU_SOURCE -Iinclude -MMD -MP
PREFIX  ?= $(if $(TERMUX_VERSION),/data/data/com.termux/files/usr,/usr/local)

BIN  := build/phone-remote
SRC  := $(wildcard src/*.c)
OBJ  := $(SRC:src/%.c=build/%.o)

.PHONY: all demo install uninstall clean

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^

build/%.o: src/%.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

build:
	mkdir -p $@

demo: $(BIN)
	./$(BIN) demo

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/phone-remote

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/phone-remote

clean:
	rm -f build/*.o build/*.d $(BIN)

-include $(OBJ:.o=.d)
