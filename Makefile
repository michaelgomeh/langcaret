PREFIX  ?= $(HOME)/.local
CFLAGS  ?= -O2
CFLAGS  += -std=gnu11 -Wall -Wextra -Ibuild $(shell pkg-config --cflags wayland-client pangocairo)
LDLIBS   = $(shell pkg-config --libs wayland-client pangocairo)
WP       = $(shell pkg-config --variable=pkgdatadir wayland-protocols)
XML      = protocols/input-method-unstable-v2.xml protocols/wlr-layer-shell-unstable-v1.xml \
           $(WP)/stable/xdg-shell/xdg-shell.xml $(WP)/stable/viewporter/viewporter.xml \
           $(WP)/unstable/xdg-output/xdg-output-unstable-v1.xml

langcaret: langcaret.c labels.h build/.protocols
	$(CC) $(CFLAGS) $(LDFLAGS) langcaret.c build/*.c -o $@ $(LDLIBS)

build/.protocols: $(XML)
	mkdir -p build
	for x in $(XML); do n=$$(basename $$x .xml); \
	  wayland-scanner client-header $$x build/$$n-client-protocol.h && \
	  wayland-scanner private-code $$x build/$$n.c || exit 1; done
	touch $@

install: langcaret
	install -Dm755 langcaret $(PREFIX)/bin/langcaret

test:
	$(CC) -std=gnu11 -Wall -Wextra test_labels.c -o test_labels && ./test_labels && rm -f test_labels

clean:
	rm -rf build langcaret test_labels

.PHONY: install test clean
