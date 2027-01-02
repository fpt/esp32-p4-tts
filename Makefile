# Development apps for components/p4_tts. `make help` lists the targets.
#   APP=en   the runtime in English (the default)
#   APP=ja   the same in Japanese
#   APP=de, es, fr, it   the same in German, Spanish, French and Italian: TEXT is phonemes
#   APP=chibi   the Japanese engine alone, for its development, in tests/chibi_app/
# They replace each other on the board. en, ja and chibi share one partition table, so the models stay; de, es, fr and it
# have another, with one model.
#   L2=256   the L2 cache size Leokani recommends (default 128); each has its own build directory

IDF   ?= $(HOME)/esp/esp-idf-v6
PORT  ?= $(firstword $(wildcard /dev/cu.wchusbserial*))
L2    ?= 128
APP   ?= en
BUILD := build-$(APP)-l2_$(L2)
APP_DIR := $(if $(filter chibi,$(APP)),tests/chibi_app,.)
DEFAULTS := sdkconfig.defaults sdkconfig.l2_$(L2) $(wildcard sdkconfig.$(APP))
TEXT_en = Hello! This is speech made on the board.
TEXT_de = hˈaloː! viː vɑːɾ dIn tˈɑːk?
TEXT_es = ˈola! kˈe tˈal ˈa ˈiðo tu ðˈia?
TEXT_fr = bɔ̃ʒˈuʁ ! kɔmˌɑ̃ sɛ pasˈe ta ʒuʁnˈe ?
TEXT_it = ʧˈao! komˈɛ andˈata la tˌʊa ʤornˈata?
TEXT  ?= $(or $(TEXT_$(APP)),こんにちは。この声はボードの上で作っています。)

ifeq ($(filter en ja de es fr it chibi,$(APP)),)
$(error APP is en, ja, de, es, fr, it or chibi)
endif

space := $(subst ,, )
ACTIVATE = export PATH=/opt/homebrew/bin:$$PATH && . $(IDF)/export.sh >/dev/null 2>&1
IDF_PY = $(ACTIVATE) && idf.py -C $(APP_DIR) -B $(BUILD) -DSDKCONFIG=$(CURDIR)/$(BUILD)/sdkconfig \
	-DSDKCONFIG_DEFAULTS="$(subst $(space),;,$(strip $(addprefix $(CURDIR)/,$(DEFAULTS))))"
BOARD = uv run tools/board.py $(PORT)

.PHONY: help build flash models bench say stream dump test check check-memory check-kitten pack clean port

help: ## List the targets
	@awk -F ':.*## ' '/^[a-z0-9-]+:.*## / { printf "  %-12s %s\n", $$1, $$2 }' $(MAKEFILE_LIST)

# An sdkconfig keeps its old values when the defaults change, so a newer default starts it afresh.
build: ## Build the app
	@if [ -n "$$(find $(DEFAULTS) components/p4_tts/Kconfig -newer $(BUILD)/sdkconfig 2>/dev/null)" ]; then rm -f $(BUILD)/sdkconfig; fi
	$(IDF_PY) build

flash: build port ## Build and flash the app (models stay)
	$(IDF_PY) -p $(PORT) -b 2000000 flash

ifeq ($(APP),chibi)
models: ## Download the models of APP and write those the board doesn't have
	$(MAKE) models APP=ja
else
models: build port
	uv run components/p4_tts/tools/models.py flash --build $(BUILD) --port $(PORT) --baud 2000000
endif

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
	uv run tests/check_board.py $(PORT) models/chibi-yomi-q8.bin
endif

check: ## Compare the engines with their references on this computer, and test the scheduler
	uv run tools/chibi_reference.py
	@$(MAKE) --no-print-directory -j5 $(CHECKS)
	@$(MAKE) --no-print-directory check-memory
	@$(MAKE) --no-print-directory check-kitten

FUZZ := $(addprefix fuzz-,english japanese japanese-rules kitten)
.PHONY: fuzz $(FUZZ)
SECONDS_EACH ?= 60
SANITIZER ?= address
fuzz: ## Search for texts that break the engines (SECONDS_EACH=60, on Linux also SANITIZER=memory); needs clang with libFuzzer
	@$(MAKE) --no-print-directory -j4 $(FUZZ)
$(FUZZ): fuzz-%:
	uv run tests/fuzz.py $* --seconds $(SECONDS_EACH) --sanitizer $(SANITIZER)

MEMORY := $(addprefix check-memory-,english japanese german)
.PHONY: $(MEMORY)
check-memory: ## Give the engines odd texts, files and too little memory, with the address sanitizer (on Linux with clang also SANITIZER=memory)
	@$(MAKE) --no-print-directory -j3 $(MEMORY)
$(MEMORY): check-memory-%:
	uv run tests/check_memory.py $* $(SANITIZER)

# Each language's check uses all cores by itself.
check-kitten: ## Compare the engine of the other four languages with the float model
	uv run tests/check_kitten_text.py
	for l in german spanish french italian; do uv run tests/check_kitten.py $$l || exit 1; done

CHECKS := check-tts check-yomi check-queue check-schedule check-streaming
.PHONY: $(CHECKS)
check-tts:
	uv run tests/check_tts.py models/chibi-tts-q8.bin models/reference/tts --min-snr 30
check-yomi:
	uv run tests/check_yomi.py models/chibi-yomi-q8.bin models/reference/yomi --allow 1
check-queue:
	uv run tests/check_queue.py models/chibi-yomi-q8.bin
check-schedule:
	uv run tests/check_schedule.py
check-streaming:
	uv run tests/check_streaming.py

pack: ## Make the component's archive in dist/, as it would be uploaded
	$(ACTIVATE) && compote manifest lint components/p4_tts && \
	compote component pack --project-dir components/p4_tts --name p4_tts --dest-dir $(CURDIR)/dist

clean: ## Remove the build directories
	rm -rf build-* tests/chibi_app/build-*

port:
	@test -n "$(PORT)" || { echo "No board found: plug it in or pass PORT=/dev/cu.xxx" >&2; exit 1; }
