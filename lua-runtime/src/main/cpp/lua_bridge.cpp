// lua_bridge.cpp — JNI-мост Lua 5.4.6 <-> Android (модуль lua-runtime).
//
// Возможности, доступные Lua-скрипту (глобальные таблицы host и mem — одна таблица):
//   host.read_u8/u16/u32/u64(addr)  host.read_i8/i16/i32/i64(addr)
//   host.read_f32/f64(addr)         host.read_bytes(addr, n) -> string
//   host.write_u8/.../write_u64(addr, value)
//   host.write_i8/i16/i32/i64(addr, value)  host.write_f32/f64(addr, value)
//   host.write_bytes(addr, string)  host.patch(addr, string)
//   host.patch_hex(addr, "DE AD BE EF")
//   host.call(addr, {int args}, {double args}) -> ret_x0, ret_d0   (arm64-v8a, x86_64)
//   host.call_i(addr, a, b, ...) -> ret_x0
//   host.maps() -> table[]  host.maps_text() -> string (/proc/self/maps)
//   host.find_module(substr) -> map|nil   host.module_base(substr) -> addr|nil
//   host.log(msg) + print() в лог (logcat / Java LogListener)
//   host.version()
//
// Песочница:
//   - открыты только _G(урезанный), table, string, math, utf8;
//     io/os/package/debug/require/dofile/loadfile/load отсутствуют;
//   - чанки грузятся только в текстовом режиме ("t": байткод запрещён),
//     каждый запуск — в свежей _ENV;
//   - лимит памяти у собственного аллокатора Lua (превышение -> Lua-ошибка);
//   - лимит времени: lua_sethook по счётчику инструкций + wall-clock deadline;
//   - print() уходит в лог, а не в stdout;
//   - все операции с памятью валидируются по /proc/self/maps: адрес должен
//     лежать внутри одной маппинг-области, чтение/исполнение — только если
//     есть права r/x, запись в r/o-область временно делается mprotect(RW)
//     и права восстанавливаются; битые адреса дают Lua-ошибку, а не SIGSEGV.
// Ошибки скрипта никогда не пробрасываются в Java исключением и не роняют
// процесс: run* возвращает их строкой (null в Java = успех).

#include <jni.h>
#include <android/log.h>

#include "lua.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <chrono>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <malloc.h>  // malloc_usable_size (bionic)
#include <sys/mman.h>
#include <unistd.h>

namespace {

const char* kLogTag = "LuaRuntime";

// ------------------------------------------------------------------ Рантайм

struct Runtime {
    lua_State* L = nullptr;
    JavaVM* vm = nullptr;
    jobject logCallback = nullptr;  // global ref на LuaRuntime (Java)
    jmethodID logMethod = nullptr;  // LuaRuntime.onLuaLog(String)
    int64_t timeoutMs = 2000;       // <= 0 — без лимита времени
    size_t memLimitBytes = 32u * 1024u * 1024u;  // 0 — без лимита памяти
    size_t memUsedBytes = 0;
    std::chrono::steady_clock::time_point deadline{};
    bool hasDeadline = false;
    bool running = false;  // lua_State уже исполняет чанк (запрет реэнтрабельности)
};

// Lua allocator: osize при ptr==NULL — не размер (тип объекта), поэтому
// старый размер берём из malloc_usable_size.
void* luaAlloc(void* ud, void* ptr, size_t /*osize*/, size_t nsize) {
    Runtime* rt = static_cast<Runtime*>(ud);
    if (nsize == 0) {
        if (ptr != nullptr) {
            size_t oldUsable = malloc_usable_size(ptr);
            rt->memUsedBytes -= std::min(rt->memUsedBytes, oldUsable);
            std::free(ptr);
        }
        return nullptr;
    }
    size_t oldUsable = ptr != nullptr ? malloc_usable_size(ptr) : 0;
    if (rt->memLimitBytes > 0) {
        if (nsize > rt->memLimitBytes) return nullptr;
        size_t base = rt->memUsedBytes - std::min(rt->memUsedBytes, oldUsable);
        if (base + nsize > rt->memLimitBytes) return nullptr;  // Lua получит ErrMem
    }
    void* np = std::realloc(ptr, nsize);
    if (np == nullptr) return nullptr;
    rt->memUsedBytes = rt->memUsedBytes - std::min(rt->memUsedBytes, oldUsable)
                       + malloc_usable_size(np);
    return np;
}

Runtime* getRuntime(lua_State* L) {
    return *static_cast<Runtime**>(lua_getextraspace(L));
}

// luaL_error форматирует через lua_pushfstring, которая знает только
// %s/%c/%d/%I/%f/%p/%U: %lld и %lx (PRIxPTR) там падают в "invalid option".
// Для printf-форматов собираем сообщение snprintf'ом и бросаем через %s.
[[noreturn]] void luaThrow(lua_State* L, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    luaL_error(L, "%s", buf);
    std::abort();  // недостижимо (luaL_error делает longjmp); закрывает noreturn-контракт
}

// Хук по счётчику инструкций: прерывает бесконечные циклы по wall-clock.
void instructionHook(lua_State* L, lua_Debug* /*ar*/) {
    Runtime* rt = getRuntime(L);
    if (rt != nullptr && rt->hasDeadline &&
        std::chrono::steady_clock::now() > rt->deadline) {
        luaThrow(L, "script timeout: exceeded %lld ms limit",
                 static_cast<long long>(rt->timeoutMs));
    }
}

// ------------------------------------------------------------------ Лог

std::string sanitizeForJavaString(const std::string& in) {
    // NewStringUTF ждёт modified UTF-8: сырой 0x00 и 4-байтовые последовательности
    // там невалидны (поведение JVM не определено). Для лога заменяем всё сомнительное на '?'.
    std::string out;
    out.reserve(in.size());
    size_t i = 0;
    while (i < in.size()) {
        unsigned char c = static_cast<unsigned char>(in[i]);
        if (c < 0x80) {
            out.push_back(c == 0 ? '?' : static_cast<char>(c));
            ++i;
            continue;
        }
        int need = (c >= 0xC2 && c <= 0xDF) ? 1 : (c >= 0xE0 && c <= 0xEF) ? 2 : -1;
        bool ok = need > 0 && (i + static_cast<size_t>(need) < in.size());
        for (int k = 1; ok && k <= need; ++k) {
            unsigned char cc = static_cast<unsigned char>(in[i + static_cast<size_t>(k)]);
            if ((cc & 0xC0) != 0x80) ok = false;
        }
        if (ok) {
            out.append(in, i, static_cast<size_t>(need) + 1);
            i += static_cast<size_t>(need) + 1;
        } else {
            out.push_back('?');
            ++i;
        }
    }
    return out;
}

void emitLog(Runtime* rt, const std::string& line) {
    if (rt != nullptr && rt->logCallback != nullptr && rt->vm != nullptr) {
        JNIEnv* env = nullptr;
        bool attached = false;
        if (rt->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
            if (rt->vm->AttachCurrentThread(&env, nullptr) == JNI_OK) {
                attached = true;
            }
        }
        if (env != nullptr) {
            jstring js = env->NewStringUTF(sanitizeForJavaString(line).c_str());
            if (js != nullptr) {
                env->CallVoidMethod(rt->logCallback, rt->logMethod, js);
                env->DeleteLocalRef(js);
                if (env->ExceptionCheck() != JNI_FALSE) env->ExceptionClear();
            }
        }
        if (attached) rt->vm->DetachCurrentThread();
        return;
    }
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "%s", sanitizeForJavaString(line).c_str());
}

int luaPrint(lua_State* L) {
    Runtime* rt = getRuntime(L);
    int n = lua_gettop(L);
    std::string out;
    for (int i = 1; i <= n; ++i) {
        size_t len = 0;
        const char* s = luaL_tolstring(L, i, &len);
        if (i > 1) out.push_back('\t');
        if (s != nullptr) out.append(s, len);
        lua_pop(L, 1);
    }
    emitLog(rt, out);
    return 0;
}

int luaHostLog(lua_State* L) {
    size_t len = 0;
    const char* s = luaL_checklstring(L, 1, &len);
    emitLog(getRuntime(L), std::string(s, len));
    return 0;
}

// ------------------------------------------------------------------ /proc/self/maps

struct MapEntry {
    uintptr_t start = 0;
    uintptr_t end = 0;  // конец (exclusive), как вторая граница в maps
    bool r = false, w = false, x = false;
    int prot = 0;
    uintptr_t offset = 0;
    unsigned long long inode = 0;
    std::string perm;
    std::string dev;
    std::string path;
};

// POD-снимок маппинга без std::string: его можно держать на стеке рядом
// с luaL_error (longjmp), не теряя деструкторы.
struct RangeInfo {
    bool ok = false;
    uintptr_t start = 0;
    uintptr_t end = 0;
    bool r = false, w = false, x = false;
    int prot = 0;
};

bool readMaps(std::vector<MapEntry>& out) {
    FILE* f = std::fopen("/proc/self/maps", "r");
    if (f == nullptr) return false;
    char line[4096];
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        unsigned long long s = 0, e = 0, off = 0, ino = 0;
        char perm[8] = {0};
        char dev[32] = {0};
        int consumed = 0;
        int n = std::sscanf(line, "%llx-%llx %7s %llx %31s %llu %n",
                            &s, &e, perm, &off, dev, &ino, &consumed);
        if (n < 6) continue;
        MapEntry m;
        m.start = static_cast<uintptr_t>(s);
        m.end = static_cast<uintptr_t>(e);
        m.offset = static_cast<uintptr_t>(off);
        m.inode = ino;
        m.perm = perm;
        m.dev = dev;
        m.r = perm[0] == 'r';
        m.w = perm[1] == 'w';
        m.x = perm[2] == 'x';
        m.prot = (m.r ? PROT_READ : 0) | (m.w ? PROT_WRITE : 0) | (m.x ? PROT_EXEC : 0);
        const char* p = line + consumed;
        while (*p == ' ' || *p == '\t') ++p;
        size_t len = std::strlen(p);
        while (len > 0 && (p[len - 1] == '\n' || p[len - 1] == '\r')) --len;
        m.path.assign(p, len);
        out.push_back(m);
    }
    std::fclose(f);
    return true;
}

RangeInfo findRange(uintptr_t addr, size_t len) {
    RangeInfo info;
    if (len == 0) return info;
    uintptr_t end = addr + len;
    if (end < addr) return info;  // overflow
    std::vector<MapEntry> maps;
    if (!readMaps(maps)) return info;
    for (const MapEntry& m : maps) {
        if (addr >= m.start && addr < m.end && end <= m.end) {
            info.ok = true;
            info.start = m.start;
            info.end = m.end;
            info.r = m.r;
            info.w = m.w;
            info.x = m.x;
            info.prot = m.prot;
            return info;
        }
    }
    return info;
}

void permString(const RangeInfo& info, char buf[5]) {
    buf[0] = info.r ? 'r' : '-';
    buf[1] = info.w ? 'w' : '-';
    buf[2] = info.x ? 'x' : '-';
    buf[3] = 'p';
    buf[4] = '\0';
}

RangeInfo requireMapped(lua_State* L, uintptr_t addr, size_t len, const char* what) {
    if (addr == 0) luaL_error(L, "%s: address is NULL", what);
    if (len == 0) luaL_error(L, "%s: size is 0", what);
    RangeInfo info = findRange(addr, len);
    if (!info.ok) {
        luaThrow(L,
                 "%s: range 0x%" PRIxPTR "..0x%" PRIxPTR
                 " is not inside a single /proc/self/maps mapping",
                 what, addr, addr + static_cast<uintptr_t>(len));
    }
    return info;
}

RangeInfo requireRange(lua_State* L, uintptr_t addr, size_t len, char need,
                       const char* what) {
    RangeInfo info = requireMapped(L, addr, len, what);
    char perm[5];
    permString(info, perm);
    if (need == 'r' && !info.r) {
        luaThrow(L, "%s: range 0x%" PRIxPTR "..0x%" PRIxPTR " is not readable (perms %s)",
                 what, addr, addr + static_cast<uintptr_t>(len), perm);
    }
    if (need == 'x' && !info.x) {
        luaThrow(L, "%s: address 0x%" PRIxPTR " is not executable (perms %s)",
                 what, addr, perm);
    }
    return info;
}

// Если область недоступна на запись — временно mprotect(RW) (без X: RWX
// запрещён W^X-политикой Android 10+ при targetSdk>=29), после записи —
// clear_cache для исполняемых областей и восстановление исходных прав.
// Никаких Lua-вызовов между созданием guard и записью нет.
class WriteGuard {
public:
    WriteGuard(lua_State* L, uintptr_t addr, size_t len, const RangeInfo& info) {
        if (info.w) return;
        long page = ::sysconf(_SC_PAGESIZE);
        if (page <= 0) page = 4096;
        uintptr_t mask = static_cast<uintptr_t>(page - 1);
        start_ = addr & ~mask;
        uintptr_t end = (addr + len + mask) & ~mask;
        length_ = static_cast<size_t>(end - start_);
        savedProt_ = info.prot;
        int want = PROT_READ | PROT_WRITE;  // без PROT_EXEC — см. комментарий класса
        if (::mprotect(reinterpret_cast<void*>(start_), length_, want) != 0) {
            luaThrow(L,
                     "write to 0x%" PRIxPTR ": mapping is not writable and "
                     "mprotect(RW) failed: %s",
                     addr, std::strerror(errno));
        }
        active_ = true;
    }
    ~WriteGuard() {
        if (!active_) return;
        if ((savedProt_ & PROT_EXEC) != 0) {
            __builtin___clear_cache(reinterpret_cast<char*>(start_),
                                    reinterpret_cast<char*>(start_ + length_));
        }
        ::mprotect(reinterpret_cast<void*>(start_), length_, savedProt_);
    }
    WriteGuard(const WriteGuard&) = delete;
    WriteGuard& operator=(const WriteGuard&) = delete;

private:
    uintptr_t start_ = 0;
    size_t length_ = 0;
    int savedProt_ = 0;
    bool active_ = false;
};

uintptr_t argAddress(lua_State* L, int idx) {
    // Адреса > INT64_MAX приходят битовыми (lua_Integer), reinterpret обратно.
    return static_cast<uintptr_t>(static_cast<uint64_t>(luaL_checkinteger(L, idx)));
}

template <typename T>
T readPod(lua_State* L, uintptr_t addr, const char* what) {
    requireRange(L, addr, sizeof(T), 'r', what);
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(addr), sizeof(T));  // без alignment-fault
    return v;
}

template <typename T>
void writePod(lua_State* L, uintptr_t addr, T v, const char* what) {
    RangeInfo info = requireMapped(L, addr, sizeof(T), what);
    WriteGuard guard(L, addr, sizeof(T), info);
    std::memcpy(reinterpret_cast<void*>(addr), &v, sizeof(T));
}

// ------------------------------------------------------------------ host.* : память

#define DEF_READ_INT(fname, ctype)                                                      \
    static int fname(lua_State* L) {                                                    \
        uintptr_t addr = argAddress(L, 1);                                              \
        ctype v = readPod<ctype>(L, addr, #fname);                                      \
        lua_pushinteger(L, static_cast<lua_Integer>(v));                                \
        return 1;                                                                       \
    }

#define DEF_WRITE_INT(fname, ctype)                                                     \
    static int fname(lua_State* L) {                                                    \
        uintptr_t addr = argAddress(L, 1);                                              \
        ctype v = static_cast<ctype>(luaL_checkinteger(L, 2));                          \
        writePod<ctype>(L, addr, v, #fname);                                            \
        return 0;                                                                       \
    }

DEF_READ_INT(readU8, uint8_t)
DEF_READ_INT(readU16, uint16_t)
DEF_READ_INT(readU32, uint32_t)
DEF_READ_INT(readU64, uint64_t)
DEF_READ_INT(readI8, int8_t)
DEF_READ_INT(readI16, int16_t)
DEF_READ_INT(readI32, int32_t)
DEF_READ_INT(readI64, int64_t)

DEF_WRITE_INT(writeU8, uint8_t)
DEF_WRITE_INT(writeU16, uint16_t)
DEF_WRITE_INT(writeU32, uint32_t)
DEF_WRITE_INT(writeU64, uint64_t)
DEF_WRITE_INT(writeI8, int8_t)
DEF_WRITE_INT(writeI16, int16_t)
DEF_WRITE_INT(writeI32, int32_t)
DEF_WRITE_INT(writeI64, int64_t)

#undef DEF_READ_INT
#undef DEF_WRITE_INT

int readF32(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    float v = readPod<float>(L, addr, "read_f32");
    lua_pushnumber(L, static_cast<lua_Number>(v));
    return 1;
}

int readF64(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    double v = readPod<double>(L, addr, "read_f64");
    lua_pushnumber(L, static_cast<lua_Number>(v));
    return 1;
}

int writeF32(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    float v = static_cast<float>(luaL_checknumber(L, 2));
    writePod<float>(L, addr, v, "write_f32");
    return 0;
}

int writeF64(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    double v = static_cast<double>(luaL_checknumber(L, 2));
    writePod<double>(L, addr, v, "write_f64");
    return 0;
}

int readBytes(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    lua_Integer n = luaL_checkinteger(L, 2);
    if (n < 0 || n > (16 << 20)) luaThrow(L, "read_bytes: size %lld out of range [0, 16MB]",
                                         static_cast<long long>(n));
    if (n == 0) {
        lua_pushstring(L, "");
        return 1;
    }
    requireRange(L, addr, static_cast<size_t>(n), 'r', "read_bytes");
    lua_pushlstring(L, reinterpret_cast<const char*>(addr), static_cast<size_t>(n));
    return 1;
}

int writeBytes(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    size_t len = 0;
    const char* s = luaL_checklstring(L, 2, &len);
    if (len == 0) return 0;
    RangeInfo info = requireMapped(L, addr, len, "write_bytes");
    WriteGuard guard(L, addr, len, info);
    std::memcpy(reinterpret_cast<void*>(addr), s, len);
    return 0;
}

int patchHex(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    const char* hex = luaL_checkstring(L, 2);
    // Проход 1: валидация и подсчёт (без аллокаций рядом с luaL_error).
    size_t nibbles = 0;
    for (const char* p = hex; *p != '\0'; ++p) {
        char c = *p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') continue;
        bool isHex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!isHex) luaL_error(L, "patch_hex: invalid character '%c'", c);
        ++nibbles;
    }
    if (nibbles == 0 || (nibbles % 2) != 0) {
        luaL_error(L, "patch_hex: hex string must contain a positive even number of digits");
    }
    size_t len = nibbles / 2;
    if (len > (1u << 20)) luaL_error(L, "patch_hex: too large (max 1MB)");
    // Диапазон валидируем ДО аллокаций: luaL_error делается longjmp'ом и
    // пропустит и free ниже, и деструкторы C++ — malloc'нутый буфер утёк бы.
    RangeInfo info = findRange(addr, len);
    if (!info.ok) {
        luaThrow(L, "patch_hex: range 0x%" PRIxPTR "..0x%" PRIxPTR " is not mapped",
                 addr, addr + static_cast<uintptr_t>(len));
    }
    unsigned char* buf = static_cast<unsigned char*>(std::malloc(len));
    if (buf == nullptr) return luaL_error(L, "patch_hex: out of memory");
    // Проход 2: упаковка нибблов.
    auto nib = [](char c) -> unsigned int {
        if (c >= '0' && c <= '9') return static_cast<unsigned int>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<unsigned int>(c - 'a' + 10);
        return static_cast<unsigned int>(c - 'A' + 10);
    };
    size_t out = 0;
    int high = -1;
    for (const char* p = hex; *p != '\0'; ++p) {
        char c = *p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') continue;
        if (high < 0) {
            high = static_cast<int>(nib(c));
        } else {
            buf[out++] = static_cast<unsigned char>((high << 4) | static_cast<int>(nib(c)));
            high = -1;
        }
    }
    // Ручной mprotect/memcpy БЕЗ luaL_error между malloc и free: каждая ветка
    // ошибки освобождает buf явно (longjmp деструкторы не вызывает — WriteGuard
    // там утекал бы). Только RW без X (W^X, см. WriteGuard); icache — после записи.
    bool protChanged = false;
    uintptr_t pageStart = addr;
    size_t pageLen = len;
    if (!info.w) {
        long page = ::sysconf(_SC_PAGESIZE);
        if (page <= 0) page = 4096;
        uintptr_t mask = static_cast<uintptr_t>(page - 1);
        uintptr_t pageEnd = (addr + len + mask) & ~mask;
        pageStart = addr & ~mask;
        pageLen = static_cast<size_t>(pageEnd - pageStart);
        if (::mprotect(reinterpret_cast<void*>(pageStart), pageLen,
                       PROT_READ | PROT_WRITE) != 0) {
            int savedErrno = errno;
            std::free(buf);
            luaL_error(L, "patch_hex: mprotect(RW) failed: %s", std::strerror(savedErrno));
        }
        protChanged = true;
    }
    std::memcpy(reinterpret_cast<void*>(addr), buf, len);
    std::free(buf);
    if (protChanged) {
        if (info.x) {
            __builtin___clear_cache(reinterpret_cast<char*>(addr),
                                    reinterpret_cast<char*>(addr + len));
        }
        ::mprotect(reinterpret_cast<void*>(pageStart), pageLen, info.prot);
    }
    return 0;
}

// ------------------------------------------------------------------ host.* : вызов функции

struct CallArgs {
    uint64_t x[8] = {};   // x0..x7 (arm64) / rdi,rsi,rdx,rcx,r8,r9 + 2 запас (x86_64)
    double d[8] = {};     // d0..d7 / xmm0..xmm7
    uintptr_t fn = 0;
    uint64_t ret_x0 = 0;
    double ret_d0 = 0.0;
};
static_assert(offsetof(CallArgs, fn) == 128, "CallArgs.fn offset must stay 128");
static_assert(offsetof(CallArgs, ret_x0) == 136, "CallArgs.ret_x0 offset must stay 136");
static_assert(offsetof(CallArgs, ret_d0) == 144, "CallArgs.ret_d0 offset must stay 144");

#if defined(__aarch64__)
// AAPCS64: кладём x0..x7/d0..d7 из CallArgs, blr по fn, сохраняем x0/d0.
// Сохраняем все используемые callee-saved регистры (x19..x28, x29, x30),
// стек перед blr остаётся выровнен по 16 байт (6 пар = 96 байт).
__attribute__((naked)) static void callTrampolineArm64(CallArgs* /*a*/) {
    __asm__ volatile(
        "stp x19, x20, [sp, #-16]!\n"
        "stp x21, x22, [sp, #-16]!\n"
        "stp x23, x24, [sp, #-16]!\n"
        "stp x25, x26, [sp, #-16]!\n"
        "stp x27, x28, [sp, #-16]!\n"
        "stp x29, x30, [sp, #-16]!\n"
        "mov x19, x0\n"
        "ldp x0, x1, [x19]\n"
        "ldp x2, x3, [x19, #16]\n"
        "ldp x4, x5, [x19, #32]\n"
        "ldp x6, x7, [x19, #48]\n"
        "ldr d0, [x19, #64]\n"
        "ldr d1, [x19, #72]\n"
        "ldr d2, [x19, #80]\n"
        "ldr d3, [x19, #88]\n"
        "ldr d4, [x19, #96]\n"
        "ldr d5, [x19, #104]\n"
        "ldr d6, [x19, #112]\n"
        "ldr d7, [x19, #120]\n"
        "ldr x16, [x19, #128]\n"
        "blr x16\n"
        "str x0, [x19, #136]\n"
        "str d0, [x19, #144]\n"
        "ldp x29, x30, [sp], #16\n"
        "ldp x27, x28, [sp], #16\n"
        "ldp x25, x26, [sp], #16\n"
        "ldp x23, x24, [sp], #16\n"
        "ldp x21, x22, [sp], #16\n"
        "ldp x19, x20, [sp], #16\n"
        "ret\n"
        ::: "memory");
}
#elif defined(__x86_64__)
// System V AMD64: rdi,rsi,rdx,rcx,r8,r9 + xmm0..7. Три push перед call
// дают rsp%16==8 на входе цели, как требует ABI.
__attribute__((naked)) static void callTrampolineX64(CallArgs* /*a*/) {
    __asm__ volatile(
        "push %%rbp\n"
        "mov %%rsp, %%rbp\n"
        "push %%rbx\n"
        "push %%r12\n"
        "mov %%rdi, %%rbx\n"
        "mov 0(%%rbx), %%rdi\n"
        "mov 8(%%rbx), %%rsi\n"
        "mov 16(%%rbx), %%rdx\n"
        "mov 24(%%rbx), %%rcx\n"
        "mov 32(%%rbx), %%r8\n"
        "mov 40(%%rbx), %%r9\n"
        "movq 64(%%rbx), %%xmm0\n"
        "movq 72(%%rbx), %%xmm1\n"
        "movq 80(%%rbx), %%xmm2\n"
        "movq 88(%%rbx), %%xmm3\n"
        "movq 96(%%rbx), %%xmm4\n"
        "movq 104(%%rbx), %%xmm5\n"
        "movq 112(%%rbx), %%xmm6\n"
        "movq 120(%%rbx), %%xmm7\n"
        "call *128(%%rbx)\n"
        "mov %%rax, 136(%%rbx)\n"
        "movq %%xmm0, 144(%%rbx)\n"
        "pop %%r12\n"
        "pop %%rbx\n"
        "pop %%rbp\n"
        "ret\n"
        ::: "memory");
}
#endif

void invokeCall(lua_State* L, CallArgs& args) {
#if defined(__aarch64__)
    callTrampolineArm64(&args);
#elif defined(__x86_64__)
    callTrampolineX64(&args);
#else
    (void)args;
    luaL_error(L, "host.call is not implemented for this ABI (supported: arm64-v8a, x86_64)");
#endif
}

void fillIntArgsTable(lua_State* L, int idx, uint64_t out[8]) {
    if (lua_isnil(L, idx)) return;
    luaL_checktype(L, idx, LUA_TTABLE);
    for (int i = 1; i <= 8; ++i) {
        lua_geti(L, idx, i);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            break;
        }
        out[i - 1] = static_cast<uint64_t>(luaL_checkinteger(L, -1));
        lua_pop(L, 1);
    }
}

void fillFloatArgsTable(lua_State* L, int idx, double out[8]) {
    if (lua_isnil(L, idx)) return;
    luaL_checktype(L, idx, LUA_TTABLE);
    for (int i = 1; i <= 8; ++i) {
        lua_geti(L, idx, i);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            break;
        }
        out[i - 1] = static_cast<double>(luaL_checknumber(L, -1));
        lua_pop(L, 1);
    }
}

// host.call(addr, {ints...}, {doubles...}) -> ret_x0 (integer), ret_d0 (number)
int hostCall(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    requireRange(L, addr, 1, 'x', "call");
    CallArgs args;
    args.fn = addr;
    if (lua_gettop(L) >= 2) fillIntArgsTable(L, 2, args.x);
    if (lua_gettop(L) >= 3) fillFloatArgsTable(L, 3, args.d);
    invokeCall(L, args);
    lua_pushinteger(L, static_cast<lua_Integer>(args.ret_x0));
    lua_pushnumber(L, static_cast<lua_Number>(args.ret_d0));
    return 2;
}

// host.call_i(addr, a, b, ...) -> ret_x0 — удобная форма для целых аргументов.
int hostCallI(lua_State* L) {
    uintptr_t addr = argAddress(L, 1);
    requireRange(L, addr, 1, 'x', "call_i");
    CallArgs args;
    args.fn = addr;
    int nargs = lua_gettop(L) - 1;
    for (int i = 0; i < 8 && i < nargs; ++i) {
        args.x[i] = static_cast<uint64_t>(luaL_checkinteger(L, 2 + i));
    }
    invokeCall(L, args);
    lua_pushinteger(L, static_cast<lua_Integer>(args.ret_x0));
    return 1;
}

// ------------------------------------------------------------------ host.* : maps

void pushMapEntry(lua_State* L, const MapEntry& m) {
    lua_newtable(L);
    lua_pushinteger(L, static_cast<lua_Integer>(m.start));
    lua_setfield(L, -2, "first");
    lua_pushinteger(L, static_cast<lua_Integer>(m.end));  // exclusive, как в /proc/self/maps
    lua_setfield(L, -2, "last");
    lua_pushinteger(L, static_cast<lua_Integer>(m.end - m.start));
    lua_setfield(L, -2, "size");
    lua_pushinteger(L, static_cast<lua_Integer>(m.offset));
    lua_setfield(L, -2, "offset");
    lua_pushinteger(L, static_cast<lua_Integer>(m.inode));
    lua_setfield(L, -2, "inode");
    lua_pushstring(L, m.perm.c_str());
    lua_setfield(L, -2, "perm");
    lua_pushstring(L, m.dev.c_str());
    lua_setfield(L, -2, "dev");
    lua_pushstring(L, m.path.c_str());
    lua_setfield(L, -2, "path");
    lua_pushboolean(L, m.r);
    lua_setfield(L, -2, "r");
    lua_pushboolean(L, m.w);
    lua_setfield(L, -2, "w");
    lua_pushboolean(L, m.x);
    lua_setfield(L, -2, "x");
}

int hostMaps(lua_State* L) {
    // При ErrMem посреди pushMapEntry luaL_error (longjmp) пропустит деструктор
    // vector и утёкшие std::string путей останутся до конца процесса. Цена
    // платится только под жёстким лимитом памяти — для диагностики приемлемо.
    std::vector<MapEntry> maps;
    if (!readMaps(maps)) luaL_error(L, "cannot read /proc/self/maps");
    lua_newtable(L);
    int tbl = lua_gettop(L);
    int idx = 1;
    for (const MapEntry& m : maps) {
        pushMapEntry(L, m);
        lua_seti(L, tbl, idx++);
    }
    return 1;
}

int hostMapsText(lua_State* L) {
    FILE* f = std::fopen("/proc/self/maps", "r");
    if (f == nullptr) luaL_error(L, "cannot open /proc/self/maps");
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

const MapEntry* findFirstByPath(const std::vector<MapEntry>& maps, const char* needle) {
    for (const MapEntry& m : maps) {
        if (m.path.find(needle) != std::string::npos) return &m;
    }
    return nullptr;
}

int hostFindModule(lua_State* L) {
    const char* needle = luaL_checkstring(L, 1);
    std::vector<MapEntry> maps;
    if (!readMaps(maps)) luaL_error(L, "cannot read /proc/self/maps");
    const MapEntry* m = findFirstByPath(maps, needle);
    if (m == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    pushMapEntry(L, *m);
    return 1;
}

int hostModuleBase(lua_State* L) {
    const char* needle = luaL_checkstring(L, 1);
    std::vector<MapEntry> maps;
    if (!readMaps(maps)) luaL_error(L, "cannot read /proc/self/maps");
    const MapEntry* m = findFirstByPath(maps, needle);
    if (m == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(m->start));
    return 1;
}

int hostVersion(lua_State* L) {
    lua_pushstring(L, LUA_RELEASE " (overlaylua, sandboxed host API)");
    return 1;
}

const luaL_Reg kHostFuncs[] = {
    {"read_u8", readU8}, {"read_u16", readU16}, {"read_u32", readU32}, {"read_u64", readU64},
    {"read_i8", readI8}, {"read_i16", readI16}, {"read_i32", readI32}, {"read_i64", readI64},
    {"read_f32", readF32}, {"read_f64", readF64}, {"read_bytes", readBytes},
    {"write_u8", writeU8}, {"write_u16", writeU16}, {"write_u32", writeU32},
    {"write_u64", writeU64}, {"write_i8", writeI8}, {"write_i16", writeI16},
    {"write_i32", writeI32}, {"write_i64", writeI64},
    {"write_f32", writeF32}, {"write_f64", writeF64},
    {"write_bytes", writeBytes}, {"patch", writeBytes}, {"patch_hex", patchHex},
    {"call", hostCall}, {"call_i", hostCallI},
    {"maps", hostMaps}, {"maps_text", hostMapsText},
    {"find_module", hostFindModule}, {"module_base", hostModuleBase},
    {"log", luaHostLog}, {"version", hostVersion},
    {nullptr, nullptr},
};

// ------------------------------------------------------------------ Инициализация песочницы

bool initSandbox(Runtime* rt) {
    lua_State* L = rt->L;
    *static_cast<Runtime**>(lua_getextraspace(L)) = rt;

    // Только безопасные библиотеки. io/os/package/debug НЕ открываем:
    // нет файлового доступа, os.execute, require и introspection.
    struct Lib {
        const char* name;
        lua_CFunction fn;
    };
    const Lib libs[] = {
        {"_G", luaopen_base},   {"table", luaopen_table}, {"string", luaopen_string},
        {"math", luaopen_math}, {"utf8", luaopen_utf8},
    };
    for (const Lib& lib : libs) {
        luaL_requiref(L, lib.name, lib.fn, 1);
        lua_pop(L, 1);
    }

    // Запрещаем динамическую загрузку кода и файловый ввод.
    const char* banned[] = {"dofile", "loadfile", "load", nullptr};
    for (int i = 0; banned[i] != nullptr; ++i) {
        lua_pushnil(L);
        lua_setglobal(L, banned[i]);
    }
    // print — в лог (и на уровне _G, и в env каждого запуска).
    lua_pushcfunction(L, &luaPrint);
    lua_setfield(L, LUA_REGISTRYINDEX, "__overlay_print");
    lua_getfield(L, LUA_REGISTRYINDEX, "__overlay_print");
    lua_setglobal(L, "print");

    // Таблица host НЕ кладётся в registry: runLoadedChunk создаёт свежую
    // на каждый запуск (скрипт не должен портить её для следующих запусков).
    return true;
}

// ------------------------------------------------------------------ Запуск чанка

int luaMsgHandler(lua_State* L) {
    const char* msg = lua_tostring(L, 1);
    if (msg != nullptr) {
        luaL_traceback(L, L, msg, 1);
        return 1;
    }
    luaL_tolstring(L, 1, nullptr);
    return 1;
}

// Копирует поля таблицы-источника (вершина стека) в env (абсолютный индекс);
// исходная таблица снимается со стека. lua_next видит только присутствующие
// поля — вырезанные nil'ы (dofile/load/...) в копию не попадут.
void copyTableFieldsTo(lua_State* L, int envAbs) {
    lua_pushnil(L);
    while (lua_next(L, -2) != 0) {
        // стек: [..., src, key, value]; ключ остаётся для следующего lua_next.
        lua_pushvalue(L, -2);  // копия ключа   [..., key, value, key']
        lua_pushvalue(L, -2);  // копия значения [..., key, value, key', value']
        lua_settable(L, envAbs);  // снимает value' и key'
        lua_pop(L, 1);            // value
    }
    lua_pop(L, 1);  // src (lua_next при возврате 0 уже снял ключ)
}

// Заменяет таблицу на вершине стека её мелкой копией. Размер стека не меняется.
void replaceTopWithCopy(lua_State* L) {
    const int srcAbs = lua_gettop(L);  // таблица-источник
    lua_newtable(L);
    const int copyAbs = srcAbs + 1;
    lua_pushnil(L);
    while (lua_next(L, srcAbs) != 0) {
        // [..., src, copy, key, value]; ключ остаётся для следующего lua_next.
        lua_pushvalue(L, -2);  // копия ключа
        lua_pushvalue(L, -2);  // копия значения
        lua_settable(L, copyAbs);
        lua_pop(L, 1);  // value
    }
    lua_remove(L, srcAbs);  // [..., copy]
}

// На стеке входа: [msgh, chunk]. Оборачивает chunk в свежую песочную _ENV,
// ставит хук-лимит времени и исполняет. Пустая строка = успех.
std::string runLoadedChunk(Runtime* rt) {
    lua_State* L = rt->L;

    // Реэнтрабельность (Java-колбэк лога дёрнул run* на том же потоке во время
    // выполнения скрипта) убьёт lua_State: второй запуск на одном состоянии
    // недопустим, возвращаем ошибку вместо краша.
    if (rt->running) {
        lua_settop(L, 0);
        return "error: nested Lua run (reentrant call while a script is running)";
    }
    rt->running = true;
    struct RunningReset {
        Runtime* rt;
        ~RunningReset() { rt->running = false; }
    } runningReset{rt};

    // Свежий env на каждый запуск: мелкие копии _G и библиотек + новые таблицы
    // host/mem. Писать скрипт может только в свои копии: table.insert=nil или
    // _G.pairs=nil убьют лишь этот запуск, а не интерпретатор и следующие скрипты.
    lua_newtable(L);  // env
    const int envAbs = lua_gettop(L);

    lua_getglobal(L, "_G");
    copyTableFieldsTo(L, envAbs);

    const char* libNames[] = {"table", "string", "math", "utf8"};
    for (const char* name : libNames) {
        lua_getglobal(L, name);
        replaceTopWithCopy(L);
        lua_setfield(L, envAbs, name);
    }

    lua_newtable(L);  // host (mem — та же таблица)
    luaL_setfuncs(L, kHostFuncs, 0);
    lua_pushvalue(L, -1);
    lua_setfield(L, envAbs, "host");
    lua_setfield(L, envAbs, "mem");

    lua_pushvalue(L, envAbs);
    lua_setfield(L, envAbs, "_G");  // _G скрипта — его собственный env, не настоящий
    lua_getfield(L, LUA_REGISTRYINDEX, "__overlay_print");
    lua_setfield(L, envAbs, "print");
    // Стек: [msgh, chunk, env]
    if (lua_setupvalue(L, -2, 1) == nullptr) {  // pops env в _ENV чанка
        lua_settop(L, 0);
        return "internal error: chunk has no _ENV upvalue";
    }

    if (rt->timeoutMs > 0) {
        rt->deadline = std::chrono::steady_clock::now()
                       + std::chrono::milliseconds(rt->timeoutMs);
        rt->hasDeadline = true;
        lua_sethook(L, &instructionHook, LUA_MASKCOUNT, 5000);
    } else {
        rt->hasDeadline = false;
    }
    int status = lua_pcall(L, 0, 0, 1);
    lua_sethook(L, nullptr, 0, 0);
    rt->hasDeadline = false;

    std::string err;
    if (status != LUA_OK) {
        const char* m = lua_tostring(L, -1);
        err = (m != nullptr) ? m : "unknown Lua error";
    }
    lua_settop(L, 0);
    return err;  // пустая строка — скрипт выполнился успешно
}

std::string runFileImpl(Runtime* rt, const std::string& path) {
    lua_State* L = rt->L;
    lua_settop(L, 0);
    lua_pushcfunction(L, &luaMsgHandler);
    int st = luaL_loadfilex(L, path.c_str(), "t");  // только текст, байткод запрещён
    if (st != LUA_OK) {
        const char* m = lua_tostring(L, -1);
        std::string err = (m != nullptr) ? m : "cannot load script file";
        lua_settop(L, 0);
        return err;
    }
    return runLoadedChunk(rt);
}

std::string runStringImpl(Runtime* rt, const std::string& code, const std::string& chunkName) {
    lua_State* L = rt->L;
    lua_settop(L, 0);
    lua_pushcfunction(L, &luaMsgHandler);
    int st = luaL_loadbufferx(L, code.data(), code.size(), chunkName.c_str(), "t");
    if (st != LUA_OK) {
        const char* m = lua_tostring(L, -1);
        std::string err = (m != nullptr) ? m : "cannot load script";
        lua_settop(L, 0);
        return err;
    }
    return runLoadedChunk(rt);
}

Runtime* runtimeFrom(jlong ptr) {
    return reinterpret_cast<Runtime*>(static_cast<intptr_t>(ptr));
}

jstring toJavaStringOrNull(JNIEnv* env, const std::string& s) {
    if (s.empty()) return nullptr;  // Java: null == успех
    return env->NewStringUTF(s.c_str());
}

}  // namespace

// ------------------------------------------------------------------ JNI

extern "C" {

JNIEXPORT jlong JNICALL
Java_com_example_overlaypanel_lua_LuaRuntime_nativeCreate(JNIEnv* env, jobject /*thiz*/,
                                                          jobject callback, jlong timeoutMs,
                                                          jlong memLimitBytes) {
    try {
        Runtime* rt = new Runtime();
        rt->timeoutMs = static_cast<int64_t>(timeoutMs);
        rt->memLimitBytes = memLimitBytes > 0 ? static_cast<size_t>(memLimitBytes) : 0;
        if (env->GetJavaVM(&rt->vm) != JNI_OK) {
            delete rt;
            return 0;
        }
        if (callback != nullptr) {
            rt->logCallback = env->NewGlobalRef(callback);
            jclass cls = env->GetObjectClass(callback);
            rt->logMethod = (cls != nullptr)
                                 ? env->GetMethodID(cls, "onLuaLog", "(Ljava/lang/String;)V")
                                 : nullptr;
            if (cls != nullptr) env->DeleteLocalRef(cls);
            if (env->ExceptionCheck() != JNI_FALSE) env->ExceptionClear();
            if (rt->logMethod == nullptr) {
                if (rt->logCallback != nullptr) env->DeleteGlobalRef(rt->logCallback);
                delete rt;
                return 0;
            }
        }
        rt->L = lua_newstate(&luaAlloc, rt);
        if (rt->L == nullptr) {
            if (rt->logCallback != nullptr) env->DeleteGlobalRef(rt->logCallback);
            delete rt;
            return 0;
        }
        if (!initSandbox(rt)) {
            lua_close(rt->L);
            if (rt->logCallback != nullptr) env->DeleteGlobalRef(rt->logCallback);
            delete rt;
            return 0;
        }
        return static_cast<jlong>(reinterpret_cast<intptr_t>(rt));
    } catch (...) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "nativeCreate: exception");
        return 0;
    }
}

JNIEXPORT void JNICALL
Java_com_example_overlaypanel_lua_LuaRuntime_nativeDestroy(JNIEnv* env, jobject /*thiz*/,
                                                           jlong ptr) {
    Runtime* rt = runtimeFrom(ptr);
    if (rt == nullptr) return;
    if (rt->L != nullptr) lua_close(rt->L);
    if (rt->logCallback != nullptr) env->DeleteGlobalRef(rt->logCallback);
    delete rt;
}

JNIEXPORT jstring JNICALL
Java_com_example_overlaypanel_lua_LuaRuntime_nativeRunFile(JNIEnv* env, jobject /*thiz*/,
                                                           jlong ptr, jstring path) {
    Runtime* rt = runtimeFrom(ptr);
    if (rt == nullptr) return env->NewStringUTF("LuaRuntime is closed");
    if (path == nullptr) return env->NewStringUTF("path is null");
    const char* chars = env->GetStringUTFChars(path, nullptr);
    if (chars == nullptr) return env->NewStringUTF("invalid path");
    std::string p(chars);
    env->ReleaseStringUTFChars(path, chars);
    std::string err;
    try {
        err = runFileImpl(rt, p);
    } catch (...) {
        err = "internal native exception while running script";
    }
    return toJavaStringOrNull(env, err);
}

JNIEXPORT jstring JNICALL
Java_com_example_overlaypanel_lua_LuaRuntime_nativeRunString(JNIEnv* env, jobject /*thiz*/,
                                                             jlong ptr, jstring code,
                                                             jstring chunkName) {
    Runtime* rt = runtimeFrom(ptr);
    if (rt == nullptr) return env->NewStringUTF("LuaRuntime is closed");
    if (code == nullptr) return env->NewStringUTF("code is null");
    const char* codeChars = env->GetStringUTFChars(code, nullptr);
    if (codeChars == nullptr) return env->NewStringUTF("invalid code");
    std::string c(codeChars);
    env->ReleaseStringUTFChars(code, codeChars);
    std::string name = "=(string)";
    if (chunkName != nullptr) {
        const char* nameChars = env->GetStringUTFChars(chunkName, nullptr);
        if (nameChars != nullptr) {
            if (nameChars[0] != '\0') name = nameChars;
            env->ReleaseStringUTFChars(chunkName, nameChars);
        }
    }
    std::string err;
    try {
        err = runStringImpl(rt, c, name);
    } catch (...) {
        err = "internal native exception while running script";
    }
    return toJavaStringOrNull(env, err);
}

JNIEXPORT jboolean JNICALL
Java_com_example_overlaypanel_lua_LuaRuntime_nativeSetLimits(JNIEnv* /*env*/, jobject /*thiz*/,
                                                             jlong ptr, jlong timeoutMs,
                                                             jlong memLimitBytes) {
    Runtime* rt = runtimeFrom(ptr);
    if (rt == nullptr) return JNI_FALSE;
    rt->timeoutMs = static_cast<int64_t>(timeoutMs);
    rt->memLimitBytes = memLimitBytes > 0 ? static_cast<size_t>(memLimitBytes) : 0;
    return JNI_TRUE;
}

JNIEXPORT jlong JNICALL
Java_com_example_overlaypanel_lua_LuaRuntime_nativeMemUsed(JNIEnv* /*env*/, jobject /*thiz*/,
                                                           jlong ptr) {
    Runtime* rt = runtimeFrom(ptr);
    return rt != nullptr ? static_cast<jlong>(rt->memUsedBytes) : 0;
}

JNIEXPORT jstring JNICALL
Java_com_example_overlaypanel_lua_LuaRuntime_nativeGetVersion(JNIEnv* env, jobject /*thiz*/,
                                                              jlong /*ptr*/) {
    return env->NewStringUTF(LUA_RELEASE " (overlaylua, sandboxed host API)");
}

}  // extern "C"
