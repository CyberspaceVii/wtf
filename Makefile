CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic
LDLIBS ?= -lm

.PHONY: all clean

all: wtf

wtf: wtf.c wtf_pm.h wtf_fugue.h wtf_input.h
	$(CC) $(CPPFLAGS) -std=c99 $(CFLAGS) $(LDFLAGS) wtf.c $(LDLIBS) -o $@

clean:
	rm -f wtf
