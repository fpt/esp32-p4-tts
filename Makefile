# Development app for the runtime. `make help` lists the targets.
#   APP=ja   the app of the Japanese engine alone, in japanese/ (default: both languages); they replace each other on the board
#   L2=256   the L2 cache size Leokani recommends (default 128, the SDK's); each has its own build directory

IDF   ?= $(HOME)/esp/esp-idf-v6
PORT  ?= $(firstword $(wildcard /dev/cu.wchusbserial*))
L2    ?= 128
APP   ?= en
BUILD := build-$(if $(filter ja,$(APP)),ja-)l2_$(L2)
APP_DIR := $(if $(filter ja,$(APP)),japanese,.)
TEXT  ?= Hello! This is speech made on the board.

IDF_PY = export PATH=/opt/homebrew/bin:$$PATH && . $(IDF)/export.sh >/dev/null 2>&1 && \
	idf.py -C $(APP_DIR) -B $(BUILD) -DSDKCONFIG=$(CURDIR)/$(BUILD)/sdkconfig \
	-DSDKCONFIG_DEFAULTS="$(CURDIR)/sdkconfig.defaults;$(CURDIR)/sdkconfig.l2_$(L2)"
BOARD = uv run tools/board.py $(PORT)

.PHONY: help build flash models bench say dump test check clean port

help: ## List the targets
	@awk -F ':.*## ' '/^[a-z0-9]+:.*## / { printf "  %-8s %s\n", $$1, $$2 }' $(MAKEFILE_LIST)

# An sdkconfig keeps its old values when the defaults change, so a newer default starts it afresh.
build: ## Build the app
	@if [ -n "$$(find sdkconfig.defaults sdkconfig.l2_$(L2) components/*/Kconfig -newer $(BUILD)/sdkconfig 2>/dev/null)" ]; then rm -f $(BUILD)/sdkconfig; fi
	$(IDF_PY) build

flash: build port ## Build and flash the app (models stay)
	$(IDF_PY) -p $(PORT) -b 2000000 flash

models: port ## Download the models and write those the board doesn't have
	uv run tools/models.py flash --port $(PORT)

bench: port ## Measure the speed, silently
	$(BOARD) bench

say: port ## Speak TEXT, in the language of the app on the board
	$(BOARD) "say $(TEXT)"

dump: port ## Save TEXT's speech in out/
	$(BOARD) "dump $(TEXT)"

test: port ## Check cancelling and replacing requests (APP=ja: the SIMD kernels, and reading against the host)
	$(BOARD) test
ifeq ($(APP),ja)
	uv run components/chibi/test/check_board.py $(PORT) models/chibi-yomi-q8.bin
endif

check: ## Compare the Japanese engine with PyTorch on this computer
	uv run tools/chibi_reference.py
	uv run components/chibi/test/check_tts.py models/chibi-tts-q8.bin models/reference/tts --min-snr 30
	uv run components/chibi/test/check_yomi.py models/chibi-yomi-q8.bin models/reference/yomi --allow 1
	uv run components/chibi/test/check_queue.py models/chibi-yomi-q8.bin
	uv run components/p4_tts/test/check_language.py

clean: ## Remove the build directories
	rm -rf build-*

port:
	@test -n "$(PORT)" || { echo "No board found: plug it in or pass PORT=/dev/cu.xxx" >&2; exit 1; }
