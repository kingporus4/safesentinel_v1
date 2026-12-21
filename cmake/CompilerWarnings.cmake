include_guard(GLOBAL)

# Strict compiler warnings for first-party targets only.
# Locked standard (SYSTEM_ARCHITECTURE_AND_PLAN.md 17.2):
#   MSVC: /W4 /WX   GCC/Clang: -Wall -Wextra -Wpedantic -Wconversion -Werror
function(sentinel_apply_strict_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /WX /utf-8 /Zc:__cplusplus)
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(${target} PRIVATE
      -Wall
      -Wextra
      -Wpedantic
      -Wconversion
      -Werror
    )
  endif()
endfunction()
