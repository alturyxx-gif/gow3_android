# Included by FEX's project() (CMAKE_PROJECT_FEX_INCLUDE, see build.sh): FEX's CMake files expect to
# be the top-level project, so libgportcpu is added to FEX's build once all of its targets exist.
# EVAL expands the path now; deferred arguments are expanded when the call runs.
cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY \"${CMAKE_SOURCE_DIR}\" CALL include \"${CMAKE_CURRENT_LIST_DIR}/gportcpu.cmake\")")

# gport: Android (NDK/Bionic) build. FEX's CMake only knows Linux and Windows; Android is Linux on
# the kernel side, and the toolchain file's ANDROID variable stays set for the places that must
# tell them apart. Bionic neither declares nor exports getdents64 (FileUtils.cpp uses it):
# cpu/bionic_compat.h supplies it through syscall(2).
if(ANDROID AND CMAKE_SYSTEM_NAME STREQUAL "Android")
  set(CMAKE_SYSTEM_NAME Linux)
  add_compile_definitions(_GNU_SOURCE)
  add_compile_options("-include" "${CMAKE_CURRENT_LIST_DIR}/bionic_compat.h")
endif()
