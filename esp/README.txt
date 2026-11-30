monolink/esp -- the C core as an ESP-IDF component

The boards (ukaz, fulgur, raport, vertex) speak the wire through monolink's C
core (../c: monolink.h, ml_codec.c, ml_types.c, ml_stream.c, ml_reqtab.c), the
same code the Go binding and monoweb run. This directory only makes it
buildable by ESP-IDF; it holds no copy of the core.

  components/monolink/CMakeLists.txt     names the four core sources by path
                                         (../../../c/...), exposes monolink.h,
                                         compiles them -ffreestanding
  components/monolink/idf_component.yml  version, description; no dependency,
                                         so the component manager fetches nothing
  test/conformance_main.c, adapter_test.c
                                         the boards' host test (see below)

USE, in a board's project

  CMakeLists.txt, before project.cmake is included:
      set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../monolink/esp/components")
  main/CMakeLists.txt: add `monolink` to REQUIRES.
  #include "monolink.h" (ml_parse, ml_build, ml_unescape, ml_record_*, ml_type_check, ml_reg_parse, ...).

  The first build with the component makes dependencies.lock in the project
  (the IDF version and a hash); it is the component manager's, not a fetch.

HOST TEST, in a board: `make conformance`

  Compiles the core and the board's main/src/proto.c with
      test/conformance_main.c   the harness
      test/adapter_test.c       the board's proto layer against the table's frame
                                cases (parse, parse_lenient, parse_bytes, parse_gen,
                                encode) and what is the board's own: its frame limit,
                                its newline-free builder, arguments over 256 bytes
      ../c/test/test_conf.c, json.c   monolink's own table runner (every section),
                                unchanged
  and runs ../testdata/conformance.json (format 2). The board supplies tools/host/esp_err.h
  and defines PROTO_MAX_FRAME, proto_frame_t, proto_parse, proto_arg, proto_text and
  proto_build_v2 in main/inc/proto.h.

MONOLITH_PLATFORM, what the boards share beyond the wire

  components/monolith_platform   WiFi with reconnects, the mTLS WebSocket to the hub and
                                 its pump (mlrx glue, heartbeat, backoff), certificates and
                                 their renewal (DO:CSR, DO:CERT), signed OTA with rollback,
                                 WIFI.RSSI/UPTIME/VERSION/OTA/CERT.UNTIL, proto.c, REG texts.
  A board lists `monolith_platform` in REQUIRES, calls mp_board_set() and network_init()
  with net_cfg_t hooks (on_frame, on_connect, on_disconnect, on_tick) and ota_init() with
  ota_hooks_t (begin, before_commit, end). See include/mp_platform.h.
  HOST TEST: `make -C monolink/esp test` (conformance and mp_fmt_test); each board's
  `make test` runs it too.
