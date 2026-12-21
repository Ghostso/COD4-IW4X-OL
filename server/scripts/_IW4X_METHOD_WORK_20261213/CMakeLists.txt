cmake_minimum_required(VERSION 3.20)
project(codol_dedi C RC)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Static CRT: the server EXE should not depend on a redistributable runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

add_executable(codol_dedi
    src/main.c
    src/ol_iw4x_addr.c
    src/ol_net_host.c
    src/ol_sha1.c
    src/ol_aes128.c
    src/ol_p224.c
    src/ol_battle_host.c
    src/ol_image.c
    src/ol_start.c
    src/ol_boot.c
    src/ol_iat.c
    src/ol_probe.c
    src/ol_null_d3d9.c
    src/ol_usercmd.c
    src/ol_game.c
    src/ol_equip.c
    src/ol_weapondefs.c
    src/ol_combat.c
    src/ol_fire.c
    src/ol_server.c
    src/ol_snapshot.c
    src/ol_nav.c
    src/ol_gsc.c
)
# The reservation entry runs before the CRT heap exists: no stack cookies there.
set_source_files_properties(src/ol_start.c PROPERTIES COMPILE_OPTIONS "/GS-")
target_include_directories(codol_dedi PRIVATE src)
target_link_libraries(codol_dedi bcrypt psapi ws2_32)

if(MSVC)
    # /Os + /Gy: the host lives inside the engine image's tail section, whose
    # merged size must stay <= 0x98000 (Com_Init fails above it).  Favour code
    # size over speed and let the linker drop unused functions.
    target_compile_options(codol_dedi PRIVATE /utf-8 /W3 /Os /Gy /GL)
    # The host is linked as if it lived at HOST_RVA inside the engine image's
    # address space (the merge tool places its sections there).  See
    # tools/merge_host.py.
    target_link_options(codol_dedi PRIVATE
        /BASE:0x0EA00000
        /LTCG
        /MAP:${CMAKE_BINARY_DIR}/codol_dedi.map
        /MAPINFO:EXPORTS
        /FIXED
        /DYNAMICBASE:NO
        /SUBSYSTEM:CONSOLE
        /ENTRY:ol_start
    )
endif()
