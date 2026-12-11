cmake_minimum_required(VERSION 3.20)
project(OtomediusLifter LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

get_filename_component(XENON_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(REX_ROOT "${XENON_ROOT}/.deps/rexglue-sdk")
set(XU_ROOT "${XENON_ROOT}/.deps/xenonrecomp")

# Embed ReXGlue inja templates
set(TEMPLATE_SOURCE_DIR "${REX_ROOT}/resources/templates")
set(TEMPLATE_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/templates")
include(${REX_ROOT}/cmake/embed_template_names.cmake)
file(GLOB_RECURSE INJA_TEMPLATE_FILES "${TEMPLATE_SOURCE_DIR}/*.inja")
set(EMBEDDED_HEADERS "")
foreach(template_file ${INJA_TEMPLATE_FILES})
  file(RELATIVE_PATH REL_PATH "${TEMPLATE_SOURCE_DIR}" "${template_file}")
  embed_template_names("${REL_PATH}" CANONICAL_ID HEADER_NAME)
  list(APPEND EMBEDDED_HEADERS "${TEMPLATE_OUTPUT_DIR}/${HEADER_NAME}")
endforeach()
list(APPEND EMBEDDED_HEADERS "${TEMPLATE_OUTPUT_DIR}/embedded_templates.h")

add_custom_command(
  OUTPUT ${EMBEDDED_HEADERS}
  COMMAND ${CMAKE_COMMAND}
    -DTEMPLATE_SOURCE_DIR=${TEMPLATE_SOURCE_DIR}
    -DTEMPLATE_OUTPUT_DIR=${TEMPLATE_OUTPUT_DIR}
    -P ${REX_ROOT}/cmake/embed_templates.cmake
  DEPENDS ${INJA_TEMPLATE_FILES}
  COMMENT "Embedding ReXGlue inja templates"
  VERBATIM
)
add_custom_target(embed_templates DEPENDS ${EMBEDDED_HEADERS})

set(CODEGEN_SRC "${REX_ROOT}/src/codegen")
set(LIFTER_SOURCES
  lifter_main.cpp
  binary_view_xex.cpp
  rex_stubs.cpp

  # ReXGlue pure codegen sources (no TitleRuntime / no kernel runtime)
  ${CODEGEN_SRC}/analyze.cpp
  ${CODEGEN_SRC}/decoded_binary.cpp
  ${CODEGEN_SRC}/codegen_writer.cpp
  ${CODEGEN_SRC}/output_partition.cpp
  ${CODEGEN_SRC}/config.cpp
  ${CODEGEN_SRC}/config_keys.cpp
  ${CODEGEN_SRC}/function_graph.cpp
  ${CODEGEN_SRC}/function_scanner.cpp
  ${CODEGEN_SRC}/vtable_scanner.cpp
  ${CODEGEN_SRC}/instruction_dispatch.cpp
  ${CODEGEN_SRC}/mmio_analysis.cpp
  ${CODEGEN_SRC}/stack_forwarding.cpp
  ${CODEGEN_SRC}/phase_register.cpp
  ${CODEGEN_SRC}/phase_scan.cpp
  ${CODEGEN_SRC}/phase_discover.cpp
  ${CODEGEN_SRC}/phase_gapfill.cpp
  ${CODEGEN_SRC}/phase_merge.cpp
  ${CODEGEN_SRC}/phase_validate.cpp
  ${CODEGEN_SRC}/call_usage.cpp
  ${CODEGEN_SRC}/template_registry.cpp
  ${CODEGEN_SRC}/manifest.cpp
  ${CODEGEN_SRC}/ppc/opcode.cpp
  ${CODEGEN_SRC}/ppc/instruction.cpp
  ${CODEGEN_SRC}/ppc/disasm.cpp
  ${CODEGEN_SRC}/ppc/ppc_dis_access.c
  ${CODEGEN_SRC}/builder/context.cpp
  ${CODEGEN_SRC}/builder/comparison.cpp
  ${CODEGEN_SRC}/builder/arithmetic.cpp
  ${CODEGEN_SRC}/builder/logical.cpp
  ${CODEGEN_SRC}/builder/control_flow.cpp
  ${CODEGEN_SRC}/builder/floating_point.cpp
  ${CODEGEN_SRC}/builder/memory.cpp
  ${CODEGEN_SRC}/builder/system.cpp
  ${CODEGEN_SRC}/builder/vector.cpp

  # Disassembler + xxHash + AES + LZX
  ${REX_ROOT}/thirdparty/disasm/disasm.c
  ${REX_ROOT}/thirdparty/xxHash/xxhash.c
  ${XU_ROOT}/thirdparty/libmspack/libmspack/mspack/lzxd.c
  ${XU_ROOT}/thirdparty/tiny-AES-c/aes.c
)

add_executable(otomedius-lifter ${LIFTER_SOURCES})
add_dependencies(otomedius-lifter embed_templates)

set_source_files_properties(
  ${CODEGEN_SRC}/ppc/ppc_dis_access.c
  ${REX_ROOT}/thirdparty/disasm/disasm.c
  ${REX_ROOT}/thirdparty/disasm/ppc-dis.c
  ${REX_ROOT}/thirdparty/xxHash/xxhash.c
  ${XU_ROOT}/thirdparty/libmspack/libmspack/mspack/lzxd.c
  ${XU_ROOT}/thirdparty/tiny-AES-c/aes.c
  PROPERTIES COMPILE_OPTIONS "-w"
)

target_include_directories(otomedius-lifter PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${REX_ROOT}/include
  ${REX_ROOT}/src
  ${CODEGEN_SRC}
  ${CODEGEN_SRC}/builders
  ${TEMPLATE_OUTPUT_DIR}
  ${REX_ROOT}/thirdparty/disasm
  ${REX_ROOT}/thirdparty/xxHash
  ${REX_ROOT}/thirdparty/tomlplusplus/include
  ${REX_ROOT}/thirdparty/inja/single_include
  ${REX_ROOT}/thirdparty/inja/third_party/include
  ${REX_ROOT}/thirdparty/simde
  ${XU_ROOT}/XenonUtils
  ${XU_ROOT}/thirdparty/libmspack/libmspack/mspack
  ${XU_ROOT}/thirdparty/tiny-AES-c
  ${XU_ROOT}/thirdparty/TinySHA1
)

target_compile_definitions(otomedius-lifter PRIVATE
  NOMINMAX
  REX_PLATFORM_LINUX=1
  REX_PHYSICAL_OFFSET_IN_CODE=0
)

if(EMSCRIPTEN)
  target_include_directories(otomedius-lifter BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm_compat
  )
  target_compile_options(otomedius-lifter PRIVATE -O2 -fexceptions)
  target_link_options(otomedius-lifter PRIVATE
    -O2
    -fexceptions
    -sMODULARIZE=1
    -sEXPORT_NAME=OtomediusLifter
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=134217728
    -sMAXIMUM_MEMORY=1073741824
    -sSTACK_SIZE=8388608
    -sFORCE_FILESYSTEM=1
    -sEXPORTED_RUNTIME_METHODS=FS,callMain
    -sINVOKE_RUN=0
    -sEXIT_RUNTIME=0
  )
else()
  target_compile_options(otomedius-lifter PRIVATE -O2)
endif()
