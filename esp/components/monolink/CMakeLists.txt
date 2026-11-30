# monolink's C core (../../../c) as an ESP-IDF component.
#
# One copy of the code: the sources are monolink/c's own, named here by path,
# neither copied nor linked. A board adds this directory's parent to its
# project's EXTRA_COMPONENT_DIRS (the project's CMakeLists.txt, before
# project.cmake is included):
#
#     set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../monolink/esp/components")
#
# and lists `monolink` in REQUIRES. Nothing is fetched: the component has no
# dependencies and the sources are in the tree.
set(ML_CORE "${CMAKE_CURRENT_LIST_DIR}/../../../c")

idf_component_register(
    SRCS          "${ML_CORE}/ml_codec.c"
                  "${ML_CORE}/ml_types.c"
                  "${ML_CORE}/ml_stream.c"
                  "${ML_CORE}/ml_reqtab.c"
                  "${CMAKE_CURRENT_LIST_DIR}/mlrx.c"
    INCLUDE_DIRS  "${ML_CORE}" "${CMAKE_CURRENT_LIST_DIR}/include"
)

# mlrx.c is the boards' own: one WebSocket message, one frame (include/mlrx.h).
#
# The core makes no libc call and must not be turned into one: a loop that
# became a memcpy would be a call the wasm build (make wasm) proves it never
# makes. Every build of the core is -ffreestanding.
target_compile_options(${COMPONENT_LIB} PRIVATE -ffreestanding)
