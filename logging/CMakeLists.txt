find_package(quill CONFIG REQUIRED)

add_library(gpo_logging STATIC log.cpp)
target_include_directories(gpo_logging PUBLIC include)
target_compile_definitions(gpo_logging PUBLIC QUILL_DISABLE_NON_PREFIXED_MACROS)
target_link_libraries(gpo_logging PUBLIC quill::quill Threads::Threads)
target_compile_definitions(gpo_logging PUBLIC QUILL_COMPILE_ACTIVE_LOG_LEVEL=QUILL_COMPILE_ACTIVE_LOG_LEVEL_TRACE_L3)

target_sources(gpo_logging PRIVATE trace.cpp)
target_link_libraries(gpo_logging PRIVATE Boost::stacktrace_backtrace)
if(TARGET Boost::stacktrace_from_exception AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(gpo_logging PRIVATE Boost::stacktrace_from_exception)
  # Boost tests a weak symbol. Pull the interposer out of the static archive.
  target_link_options(gpo_logging INTERFACE -Wl,-u,__cxa_allocate_exception)
endif()
