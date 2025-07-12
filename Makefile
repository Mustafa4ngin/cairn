# Cairn build. `make` builds the static library and the CLI; `make test` runs
# the unit tests. Sanitizers: `make SANITIZE=address`.

CC      ?= cc
AR      ?= ar
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -Wall -Wextra -Wno-unused-parameter -Iinclude -Isrc
LDFLAGS ?=

ifneq ($(SANITIZE),)
CFLAGS  += -fsanitize=$(SANITIZE) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZE)
endif

SRC     := $(wildcard src/*.c)
OBJ     := $(SRC:.c=.o)
LIB     := libcairn.a

TOOLS_SRC := $(wildcard tools/*.c)
TOOLS     := $(TOOLS_SRC:.c=)

TEST_SRC  := $(wildcard tests/*.c)
TESTS     := $(TEST_SRC:.c=)

.PHONY: all clean test tools

all: $(LIB) tools

$(LIB): $(OBJ)
	$(AR) rcs $@ $(OBJ)

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

tools: $(TOOLS)

tools/%: tools/%.c $(LIB)
	$(CC) $(CFLAGS) $< $(LIB) $(LDFLAGS) -o $@

test: $(TESTS)
	@for t in $(TESTS); do echo "== $$t =="; ./$$t || exit 1; done

tests/%: tests/%.c $(LIB)
	$(CC) $(CFLAGS) $< $(LIB) $(LDFLAGS) -o $@

clean:
	rm -f $(OBJ) $(LIB) $(TOOLS) $(TESTS)
