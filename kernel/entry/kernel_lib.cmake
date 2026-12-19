# Shield OS - the kernel as a library (kernel_abi.h): kernel, userland around it and the door kernel_entry.cpp.
# Built for the package shield-kernel (programs/CMakeLists.txt) and as the copy inside the APK.
function(shield_kernel_library name os)
  file(GLOB K_SRC ${os}/kernel/*.c ${os}/kernel/crypto/*.c)
  file(GLOB U_SRC ${os}/userland/*.cpp)
  # programs delivered in packages as libraries of their own
  list(REMOVE_ITEM U_SRC ${os}/userland/browser.cpp ${os}/userland/gl_cmds.cpp ${os}/userland/sgl.cpp)
  add_library(${name} SHARED ${K_SRC} ${U_SRC} ${os}/kernel/entry/kernel_entry.cpp)
  target_include_directories(${name} PRIVATE ${os}/kernel/include ${os}/kernel ${os}/userland)
  # only shield_kernel is seen from outside: two kernels never mix their symbols
  target_compile_options(${name} PRIVATE -fvisibility=hidden $<$<COMPILE_LANGUAGE:CXX>:-fvisibility-inlines-hidden>)
  target_link_options(${name} PRIVATE -Wl,--no-undefined -Wl,-Bsymbolic -Wl,--exclude-libs,ALL)
  set_target_properties(${name} PROPERTIES PREFIX "lib")
endfunction()
