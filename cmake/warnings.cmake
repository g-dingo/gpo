# Project targets only. Inspired by Gyou's compiler warning selection.
option(GPO_SANITIZE "Instrument native tests with AddressSanitizer and UBSan" OFF)
option(GPO_HARDEN "Harden optimized Linux builds" ON)
function(gpo_compile_options target)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    return()
  endif()
  target_compile_options(${target} PRIVATE
    -g1 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
    -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Woverloaded-virtual
    -Wnull-dereference -Wdouble-promotion -Wformat=2 -Wimplicit-fallthrough
    -Wno-error=pragmas -Wno-error=unknown-pragmas)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(${target} PRIVATE -Wduplicated-cond -Wduplicated-branches
      -Wlogical-op -Wuseless-cast -Wmisleading-indentation)
  endif()
  if(GPO_SANITIZE)
    target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  elseif(GPO_HARDEN AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(optimized "$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>")
    # Explicit options avoid clashes with Gentoo's default fortification level.
    target_compile_options(${target} PRIVATE
      "$<${optimized}:-U_FORTIFY_SOURCE;-D_FORTIFY_SOURCE=3;-D_GLIBCXX_ASSERTIONS;-fstack-protector-strong;-fPIE;-fstack-clash-protection;-ftrivial-auto-var-init=zero>")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
      target_compile_options(${target} PRIVATE "$<${optimized}:-fcf-protection=full>")
    endif()
    target_link_options(${target} PRIVATE "$<${optimized}:-pie;-Wl,-z,relro,-z,now>")
  endif()
endfunction()
