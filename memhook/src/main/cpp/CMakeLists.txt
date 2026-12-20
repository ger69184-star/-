# memhook: native-агент патчинга памяти своего процесса (libmemhook.so).
cmake_minimum_required(VERSION 3.22.1)
project(memhook CXX C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(memhook SHARED
    memory_ops.cpp   # read/write (mprotect), поиск сигнатур, /proc/self/maps
    inline_hook.cpp  # inline-хуки arm64/x86_64 + тестовая заглушка
    jni_bridge.cpp   # JNI к MemHook.java
)

target_include_directories(memhook PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

target_compile_options(memhook PRIVATE
    -Wno-unused-parameter
    -Wno-sign-compare
)

# logcat (__android_log_print); mprotect/mmap/clear_cache — bionic/libc.
target_link_libraries(memhook PRIVATE log)
