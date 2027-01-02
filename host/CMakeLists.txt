cmake_minimum_required(VERSION 3.10)
project(ShieldOSHost C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
add_compile_options(-Wall -Wno-unused-parameter -Wno-format-truncation)

set(SHIELD_CPP ${CMAKE_CURRENT_LIST_DIR}/..)
file(GLOB KERNEL_SRC ${SHIELD_CPP}/kernel/*.c ${SHIELD_CPP}/kernel/crypto/*.c)
file(GLOB USER_SRC ${SHIELD_CPP}/userland/*.cpp)
# Véu and Shield GL are libraries of packages, like on the phone (programs/CMakeLists.txt)
list(REMOVE_ITEM USER_SRC ${SHIELD_CPP}/userland/browser.cpp ${SHIELD_CPP}/userland/gl_cmds.cpp ${SHIELD_CPP}/userland/sgl.cpp)
file(GLOB WEB_ENGINE ${SHIELD_CPP}/userland/web/*.cpp ${SHIELD_CPP}/userland/web/js/*.cpp)
# the stack switch of the Véu coroutines cannot run under a shadow stack (Intel CET): without this mark on coro.cpp,
# the programs are not marked as ready for one, and the system does not turn it on for them
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-fcf-protection=none SHIELD_HAS_CF_NONE)
if(SHIELD_HAS_CF_NONE AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    foreach(f ${WEB_ENGINE})
        if(f MATCHES "/js/coro\\.cpp$")
            set_source_files_properties(${f} PROPERTIES COMPILE_OPTIONS -fcf-protection=none)
        endif()
    endforeach()
endif()

find_package(Threads REQUIRED)

add_library(shieldos STATIC ${KERNEL_SRC} ${USER_SRC})
target_include_directories(shieldos PUBLIC ${SHIELD_CPP}/kernel/include ${SHIELD_CPP}/kernel ${SHIELD_CPP}/userland)
target_link_libraries(shieldos Threads::Threads z ${CMAKE_DL_LIBS})

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../tools ${CMAKE_BINARY_DIR}/tools)
add_subdirectory(${SHIELD_CPP}/programs ${CMAKE_BINARY_DIR}/programs)

add_executable(shieldos-host main.cpp ${SHIELD_CPP}/hal/hal_host.c)
target_include_directories(shieldos-host PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../tools)
target_link_libraries(shieldos-host shieldos shield_toolcore Threads::Threads)

add_executable(test_crypto tests/test_crypto.c ${SHIELD_CPP}/kernel/crypto/sha.c ${SHIELD_CPP}/kernel/crypto/sha1.c
               ${SHIELD_CPP}/kernel/crypto/chacha20poly1305.c ${SHIELD_CPP}/kernel/crypto/ed25519.c)
target_include_directories(test_crypto PRIVATE ${SHIELD_CPP}/kernel/include)

# the loader of the kernel (the part of the APK that picks the kernel of the package) and the kernel library
add_executable(test_kernel_loader tests/test_kernel_loader.c ${SHIELD_CPP}/loader/kernel_loader.c
               ${SHIELD_CPP}/kernel/crypto/sha.c ${SHIELD_CPP}/kernel/crypto/ed25519.c)
target_include_directories(test_kernel_loader PRIVATE ${SHIELD_CPP}/kernel/include ${SHIELD_CPP}/loader)
target_link_libraries(test_kernel_loader z ${CMAKE_DL_LIBS})
add_dependencies(test_kernel_loader shieldkernel)

add_executable(test_spi tests/test_spi.cpp)
target_link_libraries(test_spi shield_toolcore)

add_executable(test_session tests/test_session.cpp ${SHIELD_CPP}/hal/hal_host.c)
target_include_directories(test_session PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../tools)
target_link_libraries(test_session shieldos shield_toolcore Threads::Threads)

add_executable(test_apps tests/test_apps.cpp ${SHIELD_CPP}/hal/hal_host.c)
target_include_directories(test_apps PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../tools)
target_link_libraries(test_apps shieldos shield_toolcore Threads::Threads)

# the browser engine (userland/web) on its own: HTML, CSS, layout, images, HTTP and JavaScript
add_executable(test_web tests/test_web.cpp ${WEB_ENGINE})
target_link_libraries(test_web shieldos Threads::Threads ${CMAKE_DL_LIBS})
# what breaks the scripts of a real site (CI, informational): js_report https://www.instagram.com/
add_executable(js_report tools/js_report.cpp ${WEB_ENGINE})
target_include_directories(js_report PRIVATE ${SHIELD_CPP}/userland)
target_link_libraries(js_report shieldos Threads::Threads)
# what Véu draws for a real site (CI, informational): page_shot https://duckduckgo.com/ ddg.png
add_executable(page_shot tools/page_shot.cpp ${WEB_ENGINE} ${SHIELD_CPP}/hal/hal_host.c)
target_include_directories(page_shot PRIVATE ${SHIELD_CPP}/userland ${CMAKE_CURRENT_LIST_DIR}/../tools)
target_link_libraries(page_shot shieldos shield_toolcore Threads::Threads z)
# the frames of Véu (iframes, postMessage, taps, cookies) with pages served by the test itself
add_executable(test_frames tests/test_frames.cpp ${WEB_ENGINE} ${SHIELD_CPP}/hal/hal_host.c)
target_include_directories(test_frames PRIVATE ${SHIELD_CPP}/userland ${CMAKE_CURRENT_LIST_DIR}/../tools)
target_link_libraries(test_frames shieldos shield_toolcore Threads::Threads z)
add_test(NAME web_frames COMMAND test_frames)

# the Python interpreter (userland/python) on its own, compared with CPython by tests/python_test.py
file(GLOB PYTHON_SRC ${SHIELD_CPP}/userland/python/*.cpp)
add_executable(test_python tests/test_python.cpp ${PYTHON_SRC})
target_link_libraries(test_python Threads::Threads)

enable_testing()
add_test(NAME web COMMAND bash -c "javac -encoding UTF-8 -d '${CMAKE_BINARY_DIR}/webimg' '${CMAKE_CURRENT_LIST_DIR}/tests/WebImages.java' && java -cp '${CMAKE_BINARY_DIR}/webimg' WebImages '${CMAKE_BINARY_DIR}/webimg' && $<TARGET_FILE:test_web> '${CMAKE_BINARY_DIR}/webimg' '${CMAKE_CURRENT_LIST_DIR}/tests/webp'")
set_tests_properties(web PROPERTIES TIMEOUT 300)
# Ajustes > Restaurar (factory-reset) puts back the copies of shield-base: they must be the files of rootfs/
add_test(NAME factory_files COMMAND bash -c "cd '${CMAKE_CURRENT_LIST_DIR}/../packages/shield-base/root/usr/share/shield/factory' && find . -type f | while read -r f; do cmp \"$f\" \"${CMAKE_CURRENT_LIST_DIR}/../rootfs/$f\" || exit 1; done && for f in passwd group shadow hostname fstab firewall.rules shield/privacy.conf spi/spi.conf; do cmp etc/$f '${CMAKE_CURRENT_LIST_DIR}/../rootfs/etc/'$f || exit 1; done && ls '${CMAKE_CURRENT_LIST_DIR}/../rootfs/etc/spi/perms' | grep -v '^\\.' | while read -r p; do cmp etc/spi/perms/$p '${CMAKE_CURRENT_LIST_DIR}/../rootfs/etc/spi/perms/'$p || exit 1; done")
add_test(NAME abi COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/../tools/gen_abi.py --check)
add_test(NAME crypto COMMAND test_crypto)
add_test(NAME kernel_loader COMMAND test_kernel_loader $<TARGET_FILE:shieldkernel> ${CMAKE_BINARY_DIR}/kloader)
add_test(NAME spi_format COMMAND test_spi)
add_test(NAME system COMMAND bash ${CMAKE_CURRENT_LIST_DIR}/tests/system_test.sh
         $<TARGET_FILE:shieldos-host> $<TARGET_FILE:mkrootfs> ${CMAKE_CURRENT_LIST_DIR}/.. ${CMAKE_BINARY_DIR}/systest)
set_tests_properties(system PROPERTIES TIMEOUT 900)
add_test(NAME session COMMAND test_session ${CMAKE_BINARY_DIR}/systest/shieldos.zip ${CMAKE_BINARY_DIR}/sessiontest)
set_tests_properties(system PROPERTIES FIXTURES_SETUP rootfs)
set_tests_properties(session PROPERTIES TIMEOUT 120 FIXTURES_REQUIRED rootfs)
add_test(NAME apps COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/tests/apps_test.py ${CMAKE_BINARY_DIR} ${CMAKE_CURRENT_LIST_DIR}/..)
set_tests_properties(apps PROPERTIES TIMEOUT 900)
add_test(NAME python COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/tests/python_test.py $<TARGET_FILE:test_python>)
set_tests_properties(python PROPERTIES TIMEOUT 300)
add_test(NAME command_translation COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/../tools/i18n_native.py)
# tests of the Android app (Shield App) that use Shield OS: only when it is built from the app,
# with -DSHIELD_APP=<folder of the ShieldApp repository>
set(SHIELD_APP "" CACHE PATH "Folder of the ShieldApp repository (optional)")
if(SHIELD_APP)
  add_test(NAME interface_translation COMMAND python3 ${SHIELD_APP}/tools/i18n_ui.py)
  add_test(NAME terminal COMMAND bash -c "javac -encoding UTF-8 -d '${CMAKE_BINARY_DIR}/termtest' '${SHIELD_APP}/app/src/main/java/com/shield/app/TerminalEmulator.java' '${SHIELD_APP}/tests/TerminalTest.java' && java -cp '${CMAKE_BINARY_DIR}/termtest' com.shield.app.TerminalTest")
  add_test(NAME download COMMAND bash -c "javac -encoding UTF-8 -d '${CMAKE_BINARY_DIR}/dltest' '${SHIELD_APP}/app/src/main/java/com/shield/app/hal/Download.java' '${SHIELD_APP}/tests/DownloadTest.java' && java -cp '${CMAKE_BINARY_DIR}/dltest' DownloadTest")
endif()
