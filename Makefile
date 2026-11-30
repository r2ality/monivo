CC         ?= cc
PKG_CONFIG ?= pkg-config
PREFIX     ?= /usr/local
DATADIR    ?= $(PREFIX)/share/monivo
PKGS        = gtk+-3.0 webkit2gtk-4.1 libsoup-3.0

CFLAGS  ?= -O2
CFLAGS  += -std=c11 -Wall -Wextra -Wno-deprecated-declarations -Wno-unused-parameter \
           -I./src -DDATADIR='"$(DATADIR)"' $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS   += $(shell $(PKG_CONFIG) --libs $(PKGS))

SOURCES = src/main.c src/config.c src/tabs.c src/keybinds.c src/adblock_update.c
HEADERS = src/browser.h src/config.h

all: build

build: monivo

monivo: $(SOURCES) $(HEADERS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SOURCES) $(LDLIBS)

run: build
	./monivo

install: build
	install -Dm755 monivo $(DESTDIR)$(PREFIX)/bin/monivo
	install -Dm644 assets/index.html $(DESTDIR)$(DATADIR)/index.html
	install -Dm644 assets/canvas.js $(DESTDIR)$(DATADIR)/canvas.js
	install -Dm644 filters/default.txt $(DESTDIR)$(DATADIR)/filters/default.txt
	install -Dm644 monivo.desktop $(DESTDIR)$(PREFIX)/share/applications/monivo.desktop

clean:
	rm -f monivo

.PHONY: all build run install clean
