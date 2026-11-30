# monolink C core. Targets: test fuzz wasm wasm-ts strict all clean
#
#   make test     unit + conformance under ASan+UBSan (-fno-sanitize-recover=all)
#   make fuzz     build the libFuzzer targets (FUZZ_SECS=600 make fuzz-run runs them)
#   make wasm     freestanding wasm32 link with the TS shim: proves the core needs no libc
#   make wasm-ts  the same, copied to ../ts/core.wasm (what monoweb loads)
#   make strict   the -Werror builds, clang and gcc
#   make all      strict, test, wasm
#
# Every build of the core itself is -ffreestanding: a loop must never become a
# call to memcpy.

CLANG ?= clang
GCC   ?= gcc
LLVM  ?= /usr/lib/llvm/22/bin
WASMLD ?= $(LLVM)/wasm-ld
BUILD := build

CORE := ml_codec.c ml_types.c ml_stream.c ml_reqtab.c
HDRS := monolink.h ml_int.h
STRICT := -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Wcast-qual \
          -Wundef -Wstrict-prototypes -Wmissing-prototypes -Werror -ffreestanding -fno-stack-protector -O2
SAN := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g -O1
# tests are hosted code; the core in them is still built with -ffreestanding
TESTSRC := test/test_main.c test/json.c test/test_codec.c test/test_stream.c test/test_reqtab.c \
           test/test_types.c test/test_conf.c
TESTHDR := test/t.h test/json.h
FUZZ := frame record stream reqtab reg value build

.PHONY: all test fuzz fuzz-run wasm wasm-ts strict clean
all: strict test wasm

$(BUILD):
	mkdir -p $(BUILD)

strict: | $(BUILD)
	@for cc in $(CLANG) $(GCC); do \
	  for f in $(CORE); do \
	    echo "$$cc $$f"; $$cc $(STRICT) -c $$f -o $(BUILD)/strict.$$(basename $$cc).$$f.o || exit 1; \
	  done; \
	done
	@for cc in $(CLANG) $(GCC); do for o in -O0 -O2 -Os; do \
	  rm -f $(BUILD)/nl.*.o; \
	  for f in $(CORE); do $$cc $(STRICT) $$o -c $$f -o $(BUILD)/nl.$$f.o || exit 1; done; \
	  ld -r $(BUILD)/nl.*.o -o $(BUILD)/nolibc.o && \
	  if nm -u $(BUILD)/nolibc.o | grep -q .; then echo "$$cc $$o: undefined symbols:"; nm -u $(BUILD)/nolibc.o; exit 1; fi; \
	done; done
	@echo "strict: ok (clang and gcc, -Werror, -O0/-O2/-Os, no undefined symbol: no libc call)"

test: $(BUILD)/test_asan
	ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 $(BUILD)/test_asan ../testdata/conformance.json

# the core is compiled -ffreestanding even here; the tests are ordinary hosted C
CORE_OBJ := $(patsubst %.c,$(BUILD)/san_%.o,$(CORE))
$(BUILD)/san_%.o: %.c $(HDRS) | $(BUILD)
	$(CLANG) -std=c11 -Wall -Wextra -ffreestanding $(SAN) -c $< -o $@

$(BUILD)/test_asan: $(CORE_OBJ) $(TESTSRC) $(TESTHDR) test/rt_check.h $(HDRS) | $(BUILD)
	$(CLANG) -std=c11 -Wall -Wextra $(SAN) -I. $(CORE_OBJ) $(TESTSRC) -o $@

# The module monoweb runs (monolink/ts): the core plus wasm/ml_wasm.c, the shim that
# flattens it for a host with numbers and memory. Freestanding, no import, a
# fixed memory. The exact flags are these and nothing else; building twice
# gives the same bytes. `make wasm-ts` copies it to ../ts/core.wasm.
WASM_CC := $(CLANG) --target=wasm32 -ffreestanding -fno-stack-protector -nostdlib -std=c11 -O2 -Wall -Wextra
WASM_LD := --no-entry --gc-sections --stack-first -z stack-size=65536 --strip-all --error-limit=0
wasm: | $(BUILD)
	@for f in $(CORE) wasm/ml_wasm.c; do \
	  $(WASM_CC) -c $$f -o $(BUILD)/wasm.$$(basename $$f).o || exit 1; \
	done
	$(WASMLD) $(WASM_LD) $(BUILD)/wasm.*.o -o $(BUILD)/monolink.wasm
	python3 -I tools/wasm_imports.py $(BUILD)/monolink.wasm
	@ls -l $(BUILD)/monolink.wasm
	@echo "wasm: ok (links freestanding, no undefined symbol, no import)"

wasm-ts: wasm
	cp $(BUILD)/monolink.wasm ../ts/core.wasm
	cd ../ts && sha256sum core.wasm > core.wasm.sha256
	@echo "ts/core.wasm: $$(wc -c < ../ts/core.wasm) bytes"

fuzz: $(addprefix $(BUILD)/fuzz_,$(FUZZ))

$(BUILD)/fuzz_%: fuzz/fuzz_%.c $(CORE) $(HDRS) fuzz/fuzz_common.h | $(BUILD)
	$(CLANG) -std=c11 -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined -I. \
	  $(CORE) $< -o $@

# FUZZ_SECS per target, all in parallel; corpora under ../testdata/fuzz/<target>/
FUZZ_SECS ?= 600
fuzz-run: fuzz
	@mkdir -p $(BUILD)/fuzzwork
	@for t in $(FUZZ); do \
	  mkdir -p $(BUILD)/fuzzwork/$$t ../testdata/fuzz/$$t; \
	  ( $(BUILD)/fuzz_$$t -max_total_time=$(FUZZ_SECS) -max_len=5000 -print_final_stats=1 \
	      -artifact_prefix=$(BUILD)/fuzzwork/$$t/crash- $(BUILD)/fuzzwork/$$t ../testdata/fuzz/$$t \
	      > $(BUILD)/fuzzwork/$$t.log 2>&1; echo "$$t exit $$?" >> $(BUILD)/fuzzwork/summary.txt ) & \
	done; wait; cat $(BUILD)/fuzzwork/summary.txt

clean:
	rm -rf $(BUILD)
