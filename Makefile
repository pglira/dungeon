NAME    ?= dungeon
PREFIX  ?= $(HOME)/.local

CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter
CFLAGS  += $(shell pkg-config --cflags gtk+-3.0 x11)
LDLIBS  += $(shell pkg-config --libs   gtk+-3.0 x11) -lm

$(NAME): dungeon.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

install: $(NAME)
	install -Dm755 $(NAME) $(DESTDIR)$(PREFIX)/bin/$(NAME)

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(NAME)

clean:
	rm -f $(NAME)

.PHONY: install uninstall clean
