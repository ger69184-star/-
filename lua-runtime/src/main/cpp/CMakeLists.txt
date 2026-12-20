# lua-runtime: нативная библиотека liboverlaylua.so
# = vendored Lua 5.4.6 (MIT, см. lua/README.upstream.md) + JNI-мост lua_bridge.cpp.
cmake_minimum_required(VERSION 3.22.1)
project(overlaylua C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LUA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/lua)

# Исходники Lua 5.4.6, нужные встроенному интерпретатору.
# Сознательно НЕ компилируем: lua.c/luac.c (main), liolib/loslib/loadlib/linit
# (файловый/os/package-доступ запрещён песочницей), ldblib/lcorolib/ltests.
set(LUA_SOURCES
    ${LUA_DIR}/lapi.c
    ${LUA_DIR}/lcode.c
    ${LUA_DIR}/lctype.c
    ${LUA_DIR}/ldebug.c
    ${LUA_DIR}/ldo.c
    ${LUA_DIR}/ldump.c
    ${LUA_DIR}/lfunc.c
    ${LUA_DIR}/lgc.c
    ${LUA_DIR}/llex.c
    ${LUA_DIR}/lmem.c
    ${LUA_DIR}/lobject.c
    ${LUA_DIR}/lopcodes.c
    ${LUA_DIR}/lparser.c
    ${LUA_DIR}/lstate.c
    ${LUA_DIR}/lstring.c
    ${LUA_DIR}/ltable.c
    ${LUA_DIR}/ltm.c
    ${LUA_DIR}/lundump.c
    ${LUA_DIR}/lvm.c
    ${LUA_DIR}/lzio.c
    ${LUA_DIR}/lauxlib.c
    ${LUA_DIR}/lbaselib.c
    ${LUA_DIR}/lmathlib.c
    ${LUA_DIR}/lstrlib.c
    ${LUA_DIR}/ltablib.c
    ${LUA_DIR}/lutf8lib.c
)

add_library(overlaylua SHARED
    lua_bridge.cpp
    ${LUA_SOURCES}
)

target_include_directories(overlaylua PRIVATE
    ${LUA_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# POSIX-слой Lua (без LINUX/dlopen: package-библиотека не собирается).
target_compile_definitions(overlaylua PRIVATE LUA_USE_POSIX)

# Lua-код ворчит на unused/sign-compare — не спамим в лог сборки.
target_compile_options(overlaylua PRIVATE
    -Wno-unused-parameter
    -Wno-sign-compare
)

set_source_files_properties(${LUA_SOURCES} PROPERTIES LANGUAGE C)

# logcat (__android_log_print). malloc_usable_size/mprotect — в bionic/libc.
target_link_libraries(overlaylua PRIVATE log)
