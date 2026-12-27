CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra
LDFLAGS ?= -lncurses
PREFIX ?= /usr/local
DESTDIR ?=

all: pad

pad: pad.c
	$(CC) $(CFLAGS) pad.c -o pad $(LDFLAGS)

install: pad
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 pad $(DESTDIR)$(PREFIX)/bin/pad

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/pad

clean:
	rm -f pad

.PHONY: all install uninstall clean
