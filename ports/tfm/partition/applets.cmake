#-------------------------------------------------------------------------------
# Generates the applet table (applets.h) from the images CARDLANG_TFM_IMAGES names: each image becomes a constant
# array, read in place by the VM (IMG-12). Configuring again picks up a changed image. With it goes
# cardlang_applet_sizes.h, how much memory these applets need, from their images' headers (IMG-3).
#-------------------------------------------------------------------------------

# The 32-bit little-endian number at an offset of an image.
function(cardlang_image_number out img offset)
    file(READ "${img}" hex OFFSET ${offset} LIMIT 4 HEX)
    string(REGEX REPLACE "^(..)(..)(..)(..)$" "0x\\4\\3\\2\\1" hex "${hex}")
    math(EXPR number "${hex}")
    set(${out} ${number} PARENT_SCOPE)
endfunction()

# Writes cardlang_applets.c and cardlang_applet_sizes.h into a folder.
function(cardlang_applet_table folder)
    set(src "/* Generated from CARDLANG_TFM_IMAGES by ports/tfm/partition/applets.cmake. */\n")
    string(APPEND src "#include \"applets.h\"\n\n")
    set(table "")
    set(i 0)
    set(areas 0)
    foreach(img IN LISTS CARDLANG_TFM_IMAGES)
        if(NOT EXISTS "${img}")
            message(FATAL_ERROR "CARDLANG_TFM_IMAGES names ${img}, which doesn't exist")
        endif()
        file(READ "${img}" debug_size OFFSET 68 LIMIT 4 HEX)      # debug_size (IMG-3)
        if(NOT debug_size STREQUAL "00000000")
            message(FATAL_ERROR "${img} has debug information, which doesn't belong in flash: build it with `clc build --no-debug`")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${img}")
        foreach(offset IN ITEMS 16 20)                             # session_size and stack_need (IMG-3)
            cardlang_image_number(size "${img}" ${offset})
            if(size EQUAL 0)
                set(size 1)
            endif()
            math(EXPR areas "${areas} + (${size} + 7) / 8 * 8")    # as take() in cardlang_partition.c
        endforeach()
        file(READ "${img}" hex HEX)
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
        file(SHA256 "${img}" sha)
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," sha_bytes "${sha}")
        get_filename_component(name "${img}" NAME_WE)
        string(APPEND src "static const uint8_t image${i}[] __attribute__((aligned(4))) = {${bytes}};\n")
        string(APPEND table "    {\"${name}\", image${i}, sizeof image${i}, {${sha_bytes}}},\n")
        math(EXPR i "${i} + 1")
    endforeach()
    if(i EQUAL 0)
        string(APPEND table "    {0},\n")
    endif()
    string(APPEND src "\nconst cardlang_applet CARDLANG_APPLETS[] = {\n${table}};\n")
    string(APPEND src "const uint32_t CARDLANG_APPLET_COUNT = ${i};\n")
    file(CONFIGURE OUTPUT "${folder}/cardlang_applets.c" CONTENT "${src}" @ONLY)

    # Without applets there is one slot, since C has no empty arrays.
    set(slots ${i})
    if(slots EQUAL 0)
        set(slots 1)
    endif()
    set(sizes "/* Generated from CARDLANG_TFM_IMAGES by ports/tfm/partition/applets.cmake. */\n")
    string(APPEND sizes "#ifndef CARDLANG_APPLET_SIZES_H\n#define CARDLANG_APPLET_SIZES_H\n\n")
    string(APPEND sizes "/* The applets built in, or 1 without any. */\n#define CARDLANG_APPLET_SLOTS ${slots}u\n")
    string(APPEND sizes "/* The bytes of all their SESSION and STACK areas. */\n#define CARDLANG_APPLET_AREAS ${areas}u\n\n#endif\n")
    file(CONFIGURE OUTPUT "${folder}/cardlang_applet_sizes.h" CONTENT "${sizes}" @ONLY)
endfunction()
