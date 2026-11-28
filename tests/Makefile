CC       ?= cc
SRC      := ../source
CFLAGS   ?= -O1 -g
WFLAGS   := -std=gnu11 -Wall -Wextra -Werror -I$(SRC)
SANITIZE ?= -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
BUILD    ?= build

TESTS := test_json test_html

.PHONY: all test clean

all: $(addprefix $(BUILD)/,$(TESTS))

$(BUILD):
	@mkdir -p $@

$(BUILD)/test_json: test_json.c $(SRC)/json.c $(SRC)/json.h test.h | $(BUILD)
	$(CC) $(CFLAGS) $(WFLAGS) $(SANITIZE) -o $@ test_json.c $(SRC)/json.c -lm

$(BUILD)/test_html: test_html.c $(SRC)/html.c $(SRC)/html.h test.h | $(BUILD)
	$(CC) $(CFLAGS) $(WFLAGS) $(SANITIZE) -o $@ test_html.c $(SRC)/html.c -lm

test: all
	@set -e; for t in $(TESTS); do ./$(BUILD)/$$t; done

clean:
	rm -rf $(BUILD)
