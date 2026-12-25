# Shield OS - programs delivered in packages as libraries (see kernel/include/shield/abi.h).
# They never go into the APK: tools/build_native.sh builds them for each processor and mkrootfs puts them,
# signed, into their packages. The host build (host/CMakeLists.txt) uses them for the tests.
cmake_minimum_required(VERSION 3.10)
project(ShieldPrograms C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(SHIELD_CPP ${CMAKE_CURRENT_LIST_DIR}/..)
set(U ${SHIELD_CPP}/userland)
find_package(ZLIB REQUIRED)

# what every program takes along: helpers of the userland, its translations, the checks of signatures
set(PROGRAM_COMMON
    ${CMAKE_CURRENT_LIST_DIR}/abi_client.cpp ${CMAKE_CURRENT_LIST_DIR}/appwin_client.cpp
    ${U}/ulib.cpp ${U}/i18n.cpp ${U}/spi_format.cpp
    ${SHIELD_CPP}/kernel/crypto/sha.c ${SHIELD_CPP}/kernel/crypto/ed25519.c)

function(shield_program name)
  add_library(${name} SHARED ${PROGRAM_COMMON} ${ARGN})
  target_include_directories(${name} PRIVATE ${SHIELD_CPP}/kernel/include ${U} ${CMAKE_CURRENT_LIST_DIR})
  target_compile_options(${name} PRIVATE -Wall -Wno-unused-parameter -Wno-format-truncation
      -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fvisibility=hidden $<$<COMPILE_LANGUAGE:CXX>:-fvisibility-inlines-hidden>)
  # only shield_program() is seen from outside; nothing is left to resolve against the app
  target_link_options(${name} PRIVATE -Wl,--no-undefined -Wl,-Bsymbolic -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack
      -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL)
  if(ANDROID)
    target_link_options(${name} PRIVATE -s)
    target_link_libraries(${name} ZLIB::ZLIB log)
  else()
    find_package(Threads REQUIRED)
    target_link_libraries(${name} ZLIB::ZLIB Threads::Threads)
  endif()
  set_target_properties(${name} PROPERTIES PREFIX "")
endfunction()

file(GLOB WEB_SRC ${U}/web/*.cpp ${U}/web/js/*.cpp)
# the stack switch of the Véu coroutines cannot run under a shadow stack (Intel CET): without this mark on coro.cpp,
# the programs are not marked as ready for one, and the system does not turn it on for them
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-fcf-protection=none SHIELD_HAS_CF_NONE)
if(SHIELD_HAS_CF_NONE AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    foreach(f ${WEB_SRC})
        if(f MATCHES "/js/coro\\.cpp$")
            set_source_files_properties(${f} PROPERTIES COMPILE_OPTIONS -fcf-protection=none)
        endif()
    endforeach()
endif()
shield_program(sxweb ${CMAKE_CURRENT_LIST_DIR}/sxweb.cpp ${U}/browser.cpp ${WEB_SRC})
shield_program(sxgl ${CMAKE_CURRENT_LIST_DIR}/sxgl.cpp ${U}/gl_cmds.cpp ${U}/sgl.cpp)
shield_program(sxjava ${CMAKE_CURRENT_LIST_DIR}/sxjava.cpp)
file(GLOB PY_SRC ${U}/python/*.cpp)
shield_program(sxpython ${CMAKE_CURRENT_LIST_DIR}/sxpython.cpp ${PY_SRC})

# the kernel itself, for the package shield-kernel (kernel/include/shield/kernel_abi.h): the APK only has a
# loader and a copy of it for when the package cannot be used
include(${SHIELD_CPP}/kernel/entry/kernel_lib.cmake)
shield_kernel_library(shieldkernel ${SHIELD_CPP})
target_compile_options(shieldkernel PRIVATE -Wall -Wno-unused-parameter -Wno-format-truncation -fstack-protector-strong -D_FORTIFY_SOURCE=2)
target_link_options(shieldkernel PRIVATE -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack -Wl,-z,max-page-size=16384)
set_target_properties(shieldkernel PROPERTIES PREFIX "")
if(ANDROID)
  target_link_options(shieldkernel PRIVATE -s)
  target_link_libraries(shieldkernel ZLIB::ZLIB log dl)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(shieldkernel ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS})
endif()
