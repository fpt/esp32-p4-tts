# Development app for the runtime. `make help` lists the targets.
#   APP=en   the runtime with its English engine (the default)
#   APP=ja   the same with the Japanese one
#   APP=chibi   the Japanese engine alone, for its development, in japanese/
# They replace each other on the board.
#   L2=256   the L2 cache size Leokani recommends (default 128, the SDK's); each has its own build directory

IDF   ?= $(HOME)/esp/esp-idf-v6
PORT  ?= $(firstword $(wildcard /dev/cu.wchusbserial*))
L2    ?= 128
APP   ?= en
BUILD := build-$(APP)-l2_$(L2)
APP_DIR := $(if $(filter chibi,$(APP)),japanese,.)
DEFAULTS := sdkconfig.defaults sdkconfig.l2_$(L2) $(if $(filter ja,$(APP)),sdkconfig.ja)
MODELS := $(if $(filter en,$(APP)),lk_text lk_7m,ch_yomi ch_tts)
TEXT  ?= $(if $(filter en,$(APP)),Hello! This is speech made on the board.,こんにちは。この声はボードの上で作っています。)

ifeq ($(filter en ja chibi,$(APP)),)
$(error APP is en, ja or chibi)
endif

space := $(subst ,, )
IDF_PY = export PATH=/opt/homebrew/bin:$$PATH && . $(IDF)/export.sh >/dev/null 2>&1 && \
	idf.py -C $(APP_DIR) -B $(BUILD) -DSDKCONFIG=$(CURDIR)/$(BUILD)/sdkconfig \
	-DSDKCONFIG_DEFAULTS="$(subst $(space),;,$(strip $(addprefix $(CURDIR)/,$(DEFAULTS))))"
BOARD = uv run tools/board.py $(PORT)

.PHONY: help build flash models bench say stream dump test check clean port

help: ## List the targets
	@awk -F ':.*## ' '/^[a-z0-9]+:.*## / { printf "  %-8s %s\n", $$1, $$2 }' $(MAKEFILE_LIST)

# An sdkconfig keeps its old values when the defaults change, so a newer default starts it afresh.
build: ## Build the app
	@if [ -n "$$(find $(DEFAULTS) main/Kconfig.projbuild components/*/Kconfig -newer $(BUILD)/sdkconfig 2>/dev/null)" ]; then rm -f $(BUILD)/sdkconfig; fi
	$(IDF_PY) build

flash: build port ## Build and flash the app (models stay)
	$(IDF_PY) -p $(PORT) -b 2000000 flash

models: port ## Download the models of APP and write those the board doesn't have
	uv run tools/models.py flash --port $(PORT) $(MODELS)

bench: port ## Measure the speed, silently
	$(BOARD) bench

say: port ## Speak TEXT, in the language of the app on the board
	$(BOARD) "say $(TEXT)"

stream: port ## Speak TEXT as if it were being written
	$(BOARD) "stream $(TEXT)"

dump: port ## Save TEXT's speech in out/
	$(BOARD) "dump $(TEXT)"

test: port ## Check cancelling and replacing requests (APP=chibi: the SIMD kernels, and reading against the host)
	$(BOARD) test
ifeq ($(APP),chibi)
	uv run components/chibi/test/check_board.py $(PORT) models/chibi-yomi-q8.bin
endif

check: ## Compare the engines with their references on this computer, and test the scheduler
	uv run tools/chibi_reference.py
	@$(MAKE) --no-print-directory -j5 $(CHECKS)

CHECKS := check-tts check-yomi check-queue check-schedule check-streaming
.PHONY: $(CHECKS)
check-tts:
	uv run components/chibi/test/check_tts.py models/chibi-tts-q8.bin models/reference/tts --min-snr 30
check-yomi:
	uv run components/chibi/test/check_yomi.py models/chibi-yomi-q8.bin models/reference/yomi --allow 1
check-queue:
	uv run components/chibi/test/check_queue.py models/chibi-yomi-q8.bin
check-schedule:
	uv run components/p4_tts/test/check_schedule.py
check-streaming:
	uv run components/p4_tts/test/check_streaming.py

clean: ## Remove the build directories
	rm -rf build-*

port:
	@test -n "$(PORT)" || { echo "No board found: plug it in or pass PORT=/dev/cu.xxx" >&2; exit 1; }
