APP ?= hello
REVISION ?= 0
EXTRA_PKGS ?=
EXTRA_LIBS ?=
include app.mk
-include app.local.mk

SOURCES := $(wildcard src/*.c)
HEADERS := $(wildcard src/*.h)
PKGS := epass-app $(EXTRA_PKGS)
OUT := build/$(APP)
BIN := $(OUT)/$(APP)

.PHONY: all check package deploy plan clean init
all: $(BIN)

check:
	@printf '%s\n' "$(APP)" | grep -Eq '^[a-z][a-z0-9_-]{0,33}$$' || { echo "应用 ID 无效"; exit 1; }
	@test -n "$(STAGING_DIR)" && command -v epntool >/dev/null || { echo "请先载入 SDK 的 environment-setup"; exit 1; }
	@pkg-config --exists --print-errors $(PKGS)
	@$(CC) -dumpmachine | grep -q '^riscv64' || { echo "请使用 D1s SDK"; exit 1; }

$(BIN): check $(SOURCES) $(HEADERS) appconfig.json
	@mkdir -p build
	@rm -r -- "$(OUT)" 2>/dev/null || test ! -e "$(OUT)"
	@mkdir -p "$(OUT)"
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -ffunction-sections -fdata-sections $(SOURCES) \
		-o "$@" $(LDFLAGS) -Wl,--gc-sections $(EXTRA_LIBS) $$(pkg-config --cflags --libs $(PKGS))
	$(STRIP) "$@"
	python3 tools/config.py stage "$(APP)" "$(OUT)"
	@if test -d assets; then cp -R assets "$(OUT)/"; fi
	$(STAGE_EXTRA)

package: all
	epntool package pack "$(OUT)" --feed dist --revision "$(REVISION)"

plan: package
	epntool package plan "$(APP)" --feed dist --scope app

deploy: package
	epntool package install "$(APP)" --feed dist --scope app

init:
	python3 tools/config.py init "$(ID)" "$(NAME)"

clean:
	@rm -r -- build dist 2>/dev/null || { test ! -e build && test ! -e dist; }

HOSTCC ?= cc
TEST_CFLAGS := -Wall -Wextra -Werror -pedantic -std=c11 -Isrc $(SANITIZE)
TEST_BINS := $(addprefix build/tests/,hci gatt coyote controller receiver)
.PHONY: test
test: $(TEST_BINS)
	@set -e; for test in $^; do "$$test"; done

build/tests/hci: tests/test_hci.c src/hci.h src/hci.c
build/tests/gatt: tests/test_gatt.c src/gatt.c src/gatt.h src/hci.h src/coyote.c src/coyote.h
build/tests/coyote: tests/test_coyote.c src/coyote.c src/coyote.h tests/receiver/main/protocol.c tests/receiver/main/protocol.h
build/tests/controller: tests/test_controller.c src/controller.c src/coyote.c $(HEADERS)
build/tests/controller: TEST_CFLAGS += -pthread -ffunction-sections -Wl,--gc-sections
build/tests/receiver: tests/receiver/test_protocol.c tests/receiver/main/protocol.c tests/receiver/main/protocol.h
$(TEST_BINS):
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(if $(filter %/hci,$@),$<,$(filter-out src/controller.c,$(filter %.c,$^))) -o $@
