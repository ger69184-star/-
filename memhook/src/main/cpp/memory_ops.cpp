// memory_ops.cpp — чтение/запись памяти своего процесса и поиск сигнатур.
//
// Запись в память: диапазон валидируется по /proc/self/maps, страницы при
// необходимости временно переводятся в RW (mprotect с сохранением
// исходных прав и флага X), после memcpy права восстанавливаются и вызывается
// __builtin___clear_cache — обязательный сброс кэша инструкций после патча кода.

#include "memhook.hpp"

#include <android/log.h>

#include <cinttypes>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <sys/mman.h>
#include <unistd.h>

namespace memhook {
namespace {

thread_local std::string g_lastError;

const char* kLogTag = "MemHook";

std::string formatAddrRange(uintptr_t addr, size_t len) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "0x%" PRIxPTR "..0x%" PRIxPTR, addr,
                  addr + static_cast<uintptr_t>(len));
    return buf;
}

void permString(const RangeInfo& info, char buf[5]) {
    buf[0] = info.r ? 'r' : '-';
    buf[1] = info.w ? 'w' : '-';
    buf[2] = info.x ? 'x' : '-';
    buf[3] = 'p';
    buf[4] = '\0';
}

bool setErrorf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_lastError = buf;
    __android_log_print(ANDROID_LOG_WARN, kLogTag, "%s", buf);
    return false;
}

// Временно сделать страницы диапазона записываемыми, вернуть исходные права
// в *savedProt (0 — ничего менять не пришлось, диапазон и так writable).
bool makeWritable(uintptr_t addr, size_t len, const RangeInfo& info, int* savedProt,
                  uintptr_t* pageStart, size_t* pageLen, bool* applied) {
    *savedProt = info.prot;
    *applied = false;
    *pageStart = addr;
    *pageLen = len;
    if (info.w) return true;

    long page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) page = 4096;
    uintptr_t mask = static_cast<uintptr_t>(page - 1);
    uintptr_t start = addr & ~mask;
    uintptr_t end = (addr + len + mask) & ~mask;
    // Только RW без X: одновременные RWX запрещены W^X-политикой Android 10+
    // (targetSdk >= 29), а на время memcpy исполняемость странице не нужна —
    // icache сбрасывается вызывающим после записи (см. writeRawBytes).
    const int want = PROT_READ | PROT_WRITE;
    if (::mprotect(reinterpret_cast<void*>(start), static_cast<size_t>(end - start), want) != 0) {
        return setErrorf("mprotect(RW) for %s failed: %s", formatAddrRange(addr, len).c_str(),
                         std::strerror(errno));
    }
    *applied = true;
    *pageStart = start;
    *pageLen = static_cast<size_t>(end - start);
    logInfo("mprotect -> RW pages 0x%" PRIxPTR "..0x%" PRIxPTR " (was prot=0x%x)",
            start, start + static_cast<uintptr_t>(*pageLen), info.prot);
    return true;
}

void restoreProt(uintptr_t pageStart, size_t pageLen, int savedProt, bool applied) {
    // applied отдельным флагом: prot==0 (---p) — легальное исходное право,
    // его тоже надо восстанавливать (раньше sentinel 0 его пропускал).
    if (applied) {
        ::mprotect(reinterpret_cast<void*>(pageStart), pageLen, savedProt);
    }
}

}  // namespace

const std::string& lastError() {
    return g_lastError;
}

void clearError() {
    g_lastError.clear();
}

void setError(std::string message) {
    g_lastError = std::move(message);
    __android_log_print(ANDROID_LOG_WARN, kLogTag, "%s", g_lastError.c_str());
}

void logInfo(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "%s", buf);
}

// ------------------------------------------------------------------ maps

bool readSelfMaps(std::vector<MapEntry>& out) {
    out.clear();
    FILE* f = std::fopen("/proc/self/maps", "r");
    if (f == nullptr) {
        setErrorf("cannot open /proc/self/maps: %s", std::strerror(errno));
        return false;
    }
    char line[4096];
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        unsigned long long s = 0, e = 0, off = 0, ino = 0;
        char perm[8] = {0};
        char dev[32] = {0};
        int consumed = 0;
        int n = std::sscanf(line, "%llx-%llx %7s %llx %31s %llu %n", &s, &e, perm, &off, dev,
                            &ino, &consumed);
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
    if (!readSelfMaps(maps)) return info;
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

// ------------------------------------------------------------------ read/write

bool readMem(uintptr_t addr, uint8_t* out, size_t len) {
    if (addr == 0 || out == nullptr || len == 0) {
        return setErrorf("read_mem: null argument (addr=0x%" PRIxPTR ", len=%zu)", addr, len);
    }
    RangeInfo info = findRange(addr, len);
    if (!info.ok) {
        return setErrorf("read_mem: %s is not inside a single /proc/self/maps mapping",
                         formatAddrRange(addr, len).c_str());
    }
    if (!info.r) {
        char perm[5];
        permString(info, perm);
        return setErrorf("read_mem: %s is not readable (perms %s)",
                         formatAddrRange(addr, len).c_str(), perm);
    }
    std::memcpy(out, reinterpret_cast<const void*>(addr), len);
    logInfo("read_mem addr=0x%" PRIxPTR " len=%zu", addr, len);
    return true;
}

bool writeRawBytes(uintptr_t addr, const uint8_t* data, size_t len) {
    RangeInfo info = findRange(addr, len);
    if (!info.ok) {
        return setErrorf("write_mem: %s is not mapped", formatAddrRange(addr, len).c_str());
    }
    int savedProt = 0;
    bool protApplied = false;
    uintptr_t pageStart = addr;
    size_t pageLen = len;
    if (!makeWritable(addr, len, info, &savedProt, &pageStart, &pageLen, &protApplied)) {
        return false;
    }

    std::memcpy(reinterpret_cast<void*>(addr), data, len);
    // Сброс кэша инструкций: без него i-cache мог бы исполнить старый код.
    if ((savedProt & PROT_EXEC) != 0) {
        __builtin___clear_cache(reinterpret_cast<char*>(addr),
                                reinterpret_cast<char*>(addr + len));
    }
    restoreProt(pageStart, pageLen, savedProt, protApplied);
    logInfo("write_mem addr=0x%" PRIxPTR " len=%zu (mprotect %s)",
            addr, len, protApplied ? "applied+restored" : "not needed (already writable)");
    return true;
}

bool writeMem(uintptr_t addr, const uint8_t* data, size_t len) {
    if (addr == 0 || data == nullptr || len == 0) {
        return setErrorf("write_mem: null argument (addr=0x%" PRIxPTR ", len=%zu)", addr, len);
    }
    return writeRawBytes(addr, data, len);
}

// ------------------------------------------------------------------ сигнатуры

bool parsePattern(const char* text, Pattern& out, std::string& error) {
    out.clear();
    if (text == nullptr || text[0] == '\0') {
        error = "empty pattern";
        return false;
    }
    const char* p = text;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0') break;
        const char* tokenStart = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') ++p;
        size_t tokenLen = static_cast<size_t>(p - tokenStart);
        std::string token(tokenStart, tokenLen);
        if (token == "?" || token == "??") {
            out.push_back(PatternByte{0, true});
            continue;
        }
        if (token.size() != 2) {
            error = "bad pattern token '" + token + "' (expected two hex digits or ? wildcard)";
            return false;
        }
        auto hexVal = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int hi = hexVal(token[0]);
        int lo = hexVal(token[1]);
        if (hi < 0 || lo < 0) {
            error = "bad hex byte '" + token + "'";
            return false;
        }
        out.push_back(PatternByte{static_cast<uint8_t>((hi << 4) | lo), false});
    }
    if (out.empty()) {
        error = "empty pattern";
        return false;
    }
    return true;
}

namespace {

bool patternMatchesAt(const uint8_t* base, const Pattern& pattern) {
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (!pattern[i].wildcard && base[i] != pattern[i].value) return false;
    }
    return true;
}

}  // namespace

uintptr_t findPatternInRange(uintptr_t start, size_t len, const Pattern& pattern) {
    if (pattern.empty() || len < pattern.size() || start == 0) return 0;
    const uint8_t* base = reinterpret_cast<const uint8_t*>(start);
    size_t limit = len - pattern.size();  // последний допустимый сдвиг

    // Первый фиксированный байт ищем через memchr — заметно быстрее полного перебора.
    int anchor = -1;
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (!pattern[i].wildcard) {
            anchor = static_cast<int>(i);
            break;
        }
    }
    size_t pos = 0;
    while (pos <= limit) {
        size_t cand;
        if (anchor >= 0) {
            const uint8_t* hit = static_cast<const uint8_t*>(
                std::memchr(base + pos + anchor, pattern[anchor].value, limit - pos + 1));
            if (hit == nullptr) return 0;
            cand = static_cast<size_t>(hit - base) - static_cast<size_t>(anchor);
        } else {
            cand = pos;  // паттерн из одних wildcard — совпадение в самом начале
        }
        if (patternMatchesAt(base + cand, pattern)) return start + cand;
        pos = cand + 1;
    }
    return 0;
}

uintptr_t moduleBase(const char* moduleName) {
    if (moduleName == nullptr || moduleName[0] == '\0') return 0;
    std::vector<MapEntry> maps;
    if (!readSelfMaps(maps)) return 0;
    for (const MapEntry& m : maps) {
        if (m.path.find(moduleName) != std::string::npos) return m.start;
    }
    return 0;
}

uintptr_t findPatternInModule(const char* moduleName, const Pattern& pattern, int occurrence,
                              uintptr_t* moduleBaseOut) {
    if (moduleBaseOut != nullptr) *moduleBaseOut = 0;
    if (pattern.empty() || occurrence < 0) {
        setErrorf("find_pattern: empty pattern or negative occurrence");
        return 0;
    }
    std::vector<MapEntry> maps;
    if (!readSelfMaps(maps)) return 0;

    const bool anyModule = (moduleName == nullptr || moduleName[0] == '\0');
    int seen = 0;
    for (const MapEntry& m : maps) {
        if (!m.r) continue;  // сканируем только читаемые области
        if (!anyModule && m.path.find(moduleName) == std::string::npos) continue;
        if (moduleBaseOut != nullptr && *moduleBaseOut == 0) *moduleBaseOut = m.start;

        uintptr_t addr = m.start;
        size_t len = static_cast<size_t>(m.end - m.start);
        // Ищем occurrence-е вхождение, продолжая сканирование после каждого.
        while (true) {
            uintptr_t hit = findPatternInRange(addr, len, pattern);
            if (hit == 0) break;
            if (seen == occurrence) {
                logInfo("find_pattern module=%s addr=0x%" PRIxPTR " (occurrence %d)",
                        anyModule ? "(all)" : moduleName, hit, occurrence);
                return hit;
            }
            ++seen;
            size_t consumed = static_cast<size_t>(hit - addr) + 1;
            if (consumed >= len) break;
            addr += consumed;
            len -= consumed;
        }
    }
    logInfo("find_pattern module=%s: not found (occurrence %d)", anyModule ? "(all)" : moduleName,
            occurrence);
    return 0;
}

// ------------------------------------------------------------------ C API

}  // namespace memhook

extern "C" {

uintptr_t find_pattern(const char* pattern, const char* module_name, int occurrence) {
    memhook::Pattern parsed;
    std::string error;
    if (!memhook::parsePattern(pattern, parsed, error)) {
        memhook::setError("find_pattern: " + error);
        return 0;
    }
    return memhook::findPatternInModule(module_name, parsed, occurrence);
}

uintptr_t find_pattern_in_range(uintptr_t start, size_t len, const char* pattern) {
    memhook::Pattern parsed;
    std::string error;
    if (!memhook::parsePattern(pattern, parsed, error)) {
        memhook::setError("find_pattern_in_range: " + error);
        return 0;
    }
    memhook::RangeInfo info = memhook::findRange(start, len);
    if (!info.ok || !info.r) {
        memhook::setError("find_pattern_in_range: range is not mapped/readable");
        return 0;
    }
    uintptr_t hit = memhook::findPatternInRange(start, len, parsed);
    memhook::logInfo("find_pattern_in_range start=0x%" PRIxPTR " len=%zu -> 0x%" PRIxPTR, start,
                     len, hit);
    return hit;
}

bool read_mem(uintptr_t addr, uint8_t* out, size_t len) {
    return memhook::readMem(addr, out, len);
}

bool write_mem(uintptr_t addr, const uint8_t* data, size_t len) {
    return memhook::writeMem(addr, data, len);
}

const char* memhook_last_error() {
    return memhook::lastError().c_str();
}

}  // extern "C"
