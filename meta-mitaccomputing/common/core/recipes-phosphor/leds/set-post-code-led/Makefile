CC      ?= gcc
CFLAGS  ?= -O2
CFLAGS  += -Wall -Wextra $(shell pkg-config --cflags libsystemd json-c)
LDLIBS  += $(shell pkg-config --libs libsystemd json-c)

set-post-code-led: set-post-code-led.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

clean:
	rm -f set-post-code-led
