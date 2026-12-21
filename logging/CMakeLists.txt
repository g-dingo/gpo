find_package(quill CONFIG REQUIRED)

add_library(gpo_logging STATIC log.cpp)
target_include_directories(gpo_logging PUBLIC include)
target_compile_definitions(gpo_logging PUBLIC QUILL_DISABLE_NON_PREFIXED_MACROS)
target_link_libraries(gpo_logging PUBLIC quill::quill Threads::Threads)
