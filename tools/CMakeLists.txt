cmake_minimum_required(VERSION 3.10)
project(ShieldOSTools C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(SHIELD_CPP ${CMAKE_CURRENT_LIST_DIR}/../app/src/main/cpp)
set(SHIELD_CRYPTO
    ${SHIELD_CPP}/kernel/crypto/sha.c
    ${SHIELD_CPP}/kernel/crypto/chacha20poly1305.c
    ${SHIELD_CPP}/kernel/crypto/ed25519.c)

add_library(shield_toolcore STATIC ${SHIELD_CRYPTO} ${SHIELD_CPP}/userland/spi_format.cpp ${CMAKE_CURRENT_LIST_DIR}/zipfile.cpp)
target_include_directories(shield_toolcore PUBLIC ${SHIELD_CPP}/kernel/include ${SHIELD_CPP}/userland ${CMAKE_CURRENT_LIST_DIR})

add_executable(mkrootfs ${CMAKE_CURRENT_LIST_DIR}/mkrootfs.cpp)
target_link_libraries(mkrootfs shield_toolcore)

add_executable(spi-build ${CMAKE_CURRENT_LIST_DIR}/spi_build.cpp)
target_link_libraries(spi-build shield_toolcore)
