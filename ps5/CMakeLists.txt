# PS5 Lichii - the title: the console's frontend (ps5/src) linked with Lichii's libraries and RADV.
# CMake gathers every library the frontend needs; ps5/tools/link-title.sh does the link itself with PS5_Vulkan's
# recipe (tools/radv-link.sh), converts the result into the console's executable and lays out dist/<title ID>.
# SPDX-License-Identifier: GPL-3.0-or-later
set(LICHII_PS5_VULKAN "${PROJECT_SOURCE_DIR}/../PS5_Vulkan" CACHE PATH "PS5_Vulkan: the link recipe and the packaging tool")
set(LICHII_PS5_RADV_ARCHIVE "" CACHE FILEPATH "RADV's release archive (libvulkan_radeon.ps5.a)")

# The menu (ps5/menu): ProsperoEden's console plumbing (SDL2, RmlUi, the bitmap fonts, the pad) drawing Lichii's own
# menu and settings; SDL2, RmlUi and FreeType are pacbrew's builds for the console (ps5/tools/build.sh unpacks them).
set(LICHII_PS5_PACBREW "${PROJECT_SOURCE_DIR}/.deps/pacbrew/opt/ps5-payload-sdk/target/user/homebrew")
add_executable(lichii-ps5 src/main.cpp src/fastmem_probe.cpp src/fast_mem.cpp src/heap_profile.cpp src/cpu_sample.cpp src/vma.cpp src/platform.c src/libc_gaps.c
    menu/pad.cpp menu/audio.cpp menu/ps5_config.cpp menu/lichii_menu.cpp menu/frontend.cpp menu/bitmap_font_engine.cpp
    menu/radio_input.c menu/metadata_bridge.cpp menu/sdl_no_keyboard.c "${CMAKE_CURRENT_BINARY_DIR}/setting_names.inc")
# The names and choices Lichii's desktop settings window shows, taken from its translation table at build time.
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/setting_names.inc"
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen-setting-names.py"
        "${PROJECT_SOURCE_DIR}/src/qt_common/config/shared_translation.cpp" "${CMAKE_CURRENT_BINARY_DIR}/setting_names.inc"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen-setting-names.py" "${PROJECT_SOURCE_DIR}/src/qt_common/config/shared_translation.cpp")
target_link_libraries(lichii-ps5 PRIVATE common core audio_core video_core input_common hid_core network
    frontend_common Vulkan::Headers nlohmann_json::nlohmann_json
    "${LICHII_PS5_PACBREW}/lib/librmlui.a" "${LICHII_PS5_PACBREW}/lib/libSDL2.a"
    "${LICHII_PS5_PACBREW}/lib/libfreetype.a" "${LICHII_PS5_PACBREW}/lib/libharfbuzz.a"
    "${LICHII_PS5_PACBREW}/lib/libpng16.a" "${LICHII_PS5_PACBREW}/lib/libbz2.a" "${LICHII_PS5_PACBREW}/lib/libiconv.a"
    # (FFmpeg's AV1 decoder: its pkg-config file names no private libraries for the static link)
    "${PROJECT_SOURCE_DIR}/.deps/ps5-prefix/lib/libdav1d.a")
target_compile_definitions(lichii-ps5 PRIVATE RMLUI_STATIC_LIB)
# Lichii is built without RTTI (src/CMakeLists.txt): the frontend's classes derive from its own. RmlUi is built with
# it, so the files whose classes derive from RmlUi's have it back.
target_compile_options(lichii-ps5 PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)
set_source_files_properties(menu/frontend.cpp menu/bitmap_font_engine.cpp menu/lichii_menu.cpp PROPERTIES COMPILE_OPTIONS -frtti)
target_include_directories(lichii-ps5 PRIVATE "${PROJECT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/menu"
    "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(lichii-ps5 SYSTEM PRIVATE "${LICHII_PS5_PACBREW}/include")
create_target_directory_groups(lichii-ps5)
set_target_properties(lichii-ps5 PROPERTIES
    RULE_LAUNCH_LINK "bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/link-title.sh ${LICHII_PS5_VULKAN} $ENV{PS5_PAYLOAD_SDK} ${LICHII_PS5_RADV_ARCHIVE} --"
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/link-title.sh;${CMAKE_CURRENT_SOURCE_DIR}/sce_sys/param.json;${CMAKE_CURRENT_SOURCE_DIR}/menu/ui/lichii.rml;${CMAKE_CURRENT_SOURCE_DIR}/menu/ui/lichii.rcss")
