# The VM's source files, for every build that has the VM in it.
set(CARDLANG_VM_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/src/vm.c
    ${CMAKE_CURRENT_LIST_DIR}/src/image.c
    ${CMAKE_CURRENT_LIST_DIR}/src/interpreter.c
    ${CMAKE_CURRENT_LIST_DIR}/src/memory.c
    ${CMAKE_CURRENT_LIST_DIR}/src/natives.c
    ${CMAKE_CURRENT_LIST_DIR}/src/natives_keys.c
    ${CMAKE_CURRENT_LIST_DIR}/src/natives_one_shot.c
    ${CMAKE_CURRENT_LIST_DIR}/src/natives_multi_part.c
    ${CMAKE_CURRENT_LIST_DIR}/src/natives_codecs.c
    ${CMAKE_CURRENT_LIST_DIR}/src/native_views.c
    ${CMAKE_CURRENT_LIST_DIR}/src/identifiers.c
    ${CMAKE_CURRENT_LIST_DIR}/src/byte_source.c
    ${CMAKE_CURRENT_LIST_DIR}/src/cbor.c
    ${CMAKE_CURRENT_LIST_DIR}/src/tlv.c
    ${CMAKE_CURRENT_LIST_DIR}/src/utf8.c
    ${CMAKE_CURRENT_LIST_DIR}/src/header_check.c)
