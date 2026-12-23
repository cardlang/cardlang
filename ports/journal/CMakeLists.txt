# The storage journal as a library, for a port to add with add_subdirectory(), as ports/host/ does: atomic updates,
# transactions and recovery on raw flash. It needs nothing of the VM's. No heap, no global state.
include(sources.cmake)
include(../../vm/c/warnings.cmake)

add_library(cardlang_journal STATIC ${CARDLANG_JOURNAL_SOURCES})
target_include_directories(cardlang_journal PUBLIC .)
cardlang_warnings(cardlang_journal)
