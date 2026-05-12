# Board-level CMakeLists for M5Stack Stack-chan.
#
# The parent main/CMakeLists.txt globs only boards/<board>/*.{cc,c} at the
# top level, which misses the MIT-vendored .cpp sources we keep under
# vendor/m5stack-stackchan-MIT/. This file is included by the parent
# (when present) to extend SOURCES and INCLUDE_DIRS.

file(GLOB_RECURSE STACKCHAN_VENDOR_SRC
    ${CMAKE_CURRENT_LIST_DIR}/vendor/m5stack-stackchan-MIT/*.cpp
)
list(APPEND SOURCES ${STACKCHAN_VENDOR_SRC})

list(APPEND INCLUDE_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/vendor/m5stack-stackchan-MIT/PY32IOExpander_Class
)
