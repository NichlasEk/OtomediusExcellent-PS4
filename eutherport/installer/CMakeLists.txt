cmake_minimum_required(VERSION 3.20)
project(OtomediusEutherPortInstaller LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

set(PROVISIONER_DIR "/run/media/nichlas/Kingston1TB/EutherPort/PS4/OrbisRecompProvisioner"
    CACHE PATH "Path to OrbisRecompProvisioner")
get_filename_component(XENON_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(AES_DIR "${XENON_ROOT}/.deps/xenonrecomp/thirdparty/tiny-AES-c")

set(PROV_SOURCES
  ${PROVISIONER_DIR}/src/archive_extract.cpp
  ${PROVISIONER_DIR}/src/cracktro_ui.cpp
  ${PROVISIONER_DIR}/src/fs_utils.cpp
  ${PROVISIONER_DIR}/src/http_server.cpp
  ${PROVISIONER_DIR}/src/pad_input.cpp
  ${PROVISIONER_DIR}/src/qrcodegen.cpp
  ${PROVISIONER_DIR}/src/sha256.cpp
  ${PROVISIONER_DIR}/src/tracker_audio.cpp
)

add_executable(otomedius-installer
  main.cpp
  game_package.cpp
  ${PROV_SOURCES}
  ${AES_DIR}/aes.c
)

target_include_directories(otomedius-installer PRIVATE
  ${PROVISIONER_DIR}/include
  ${PROVISIONER_DIR}/src
  ${AES_DIR}
)

if(CMAKE_SYSTEM_NAME STREQUAL "ORBIS" OR ORBIS)
  target_compile_definitions(otomedius-installer PRIVATE __ORBIS__=1)
  target_link_libraries(otomedius-installer PRIVATE
    c kernel c++ c++abi unwind m
    SceVideoOut SceAudioOut ScePad SceUserService SceNet SceNetCtl SceSysmodule SceSystemService
  )
else()
  find_package(Threads REQUIRED)
  target_link_libraries(otomedius-installer PRIVATE Threads::Threads)
endif()
