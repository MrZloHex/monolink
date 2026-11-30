# Host tests of what the boards share: the codec's conformance table through the
# core and the platform's proto.c, the WebSocket message assembler (mlrx), and the
# platform's pure helpers (the update URL, base64, versions, the WiFi file, ...).
# No SDK, no hardware. Each board's `make test` runs this one too.
#
#     make test            (everything)
#     make conformance     (CONFORMANCE=/path/to/conformance.json)
#     make fmttest

ML          ?= $(abspath $(CURDIR)/..)
MP          := $(ML)/esp/components/monolith_platform
MLRX        := $(ML)/esp/components/monolink
CONFORMANCE ?= $(ML)/testdata/conformance.json
ML_CORE     := $(ML)/c/ml_codec.c $(ML)/c/ml_types.c $(ML)/c/ml_stream.c $(ML)/c/ml_reqtab.c
OUT         := $(CURDIR)/build-host

.PHONY: test conformance fmttest
test: fmttest conformance

conformance:
	@test -f "$(CONFORMANCE)" || { echo "no conformance table at $(CONFORMANCE)"; exit 1; }
	@mkdir -p "$(OUT)"
	@cc -std=gnu11 -Wall -Wextra \
		-I "$(ML)/esp/test/host" -I "$(MP)/include" -I "$(ML)/c" -I "$(ML)/c/test" -I "$(MLRX)/include" \
		-o "$(OUT)/conformance_test" \
		"$(ML)/esp/test/conformance_main.c" "$(ML)/esp/test/adapter_test.c" \
		"$(ML)/c/test/test_conf.c" "$(ML)/c/test/json.c" $(ML_CORE) "$(MLRX)/mlrx.c" \
		"$(MP)/src/proto.c"
	@"$(OUT)/conformance_test" "$(CONFORMANCE)"

fmttest:
	@mkdir -p "$(OUT)"
	@cc -std=gnu11 -Wall -Wextra -I "$(MP)/include" \
		-o "$(OUT)/mp_fmt_test" \
		"$(MP)/test/mp_fmt_test.c" "$(MP)/src/mp_fmt.c"
	@"$(OUT)/mp_fmt_test"
