# The storage journal's source files, for every build that has the journal in it.
set(CARDLANG_JOURNAL_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/cl_journal.c
    ${CMAKE_CURRENT_LIST_DIR}/journal_checkpoint.c
    ${CMAKE_CURRENT_LIST_DIR}/journal_flash.c
    ${CMAKE_CURRENT_LIST_DIR}/journal_index.c
    ${CMAKE_CURRENT_LIST_DIR}/journal_layout.c
    ${CMAKE_CURRENT_LIST_DIR}/journal_log.c
    ${CMAKE_CURRENT_LIST_DIR}/journal_record.c
    ${CMAKE_CURRENT_LIST_DIR}/journal_recovery.c
    ${CMAKE_CURRENT_LIST_DIR}/journal_replay.c)
