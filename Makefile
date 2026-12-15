TALOS_DIR ?= ../open-secc
HERMES_DIR ?= ../hermes

CC ?= cc
CFLAGS := -std=c11 -Wall -Wextra -Werror -O2 \
	-I$(TALOS_DIR)/crates/talos-ffi/include \
	-I$(HERMES_DIR)/include

UNAME_S := $(shell uname -s)
EXTRA_LIBS :=
ifeq ($(UNAME_S),Linux)
	EXTRA_LIBS := -ldl
endif

LIBS := $(TALOS_DIR)/target/debug/libtalos.a \
	$(HERMES_DIR)/target/debug/libhermes.a \
	-lpthread -lm $(EXTRA_LIBS)

.PHONY: all test clean

all: pylon

pylon: src/main.c
	$(CC) $(CFLAGS) src/main.c $(LIBS) -o pylon

test: pylon
	./pylon

clean:
	rm -f pylon
