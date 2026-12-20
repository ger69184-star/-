#pragma once
// memhook.hpp — публичный C++ API native-агента патчинга памяти своего процесса.
//
// Возможности:
//   - чтение/запись памяти по адресу (mprotect страниц при записи + сброс кэша
//     инструкций через __builtin___clear_cache);
//   - поиск сигнатур (паттерн "48 8B ?? C3") в памяти модуля и во всех
//     читаемых областях из /proc/self/maps;
//   - inline-хуки: пролог целевой функции сохраняется в trampoline,
//     в начало ставится переход на replacement, remove_hook восстанавливает
//     оригинальные байты (arm64-v8a и x86_64; на armeabi-v7a хуки недоступны).
//
// Все адреса валидируются по /proc/self/maps: операция за пределами одной
// маппинг-области или не с теми правами просто возвращает false
// (причину можно забрать из memhook::lastError()), а не роняет процесс.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace memhook {

// --- Ошибки и лог -----------------------------------------------------------

const std::string& lastError();
void clearError();
void setError(std::string message);

// Лог в logcat (тег "MemHook"), printf-формат.
void logInfo(const char* fmt, ...);

// --- /proc/self/maps --------------------------------------------------------

struct MapEntry {
    uintptr_t start = 0;
    uintptr_t end = 0;  // exclusive, как в файле
    bool r = false, w = false, x = false;
    int prot = 0;
    uintptr_t offset = 0;
    unsigned long long inode = 0;
    std::string perm;
    std::string dev;
    std::string path;
};

bool readSelfMaps(std::vector<MapEntry>& out);

struct RangeInfo {
    bool ok = false;
    uintptr_t start = 0;
    uintptr_t end = 0;
    bool r = false, w = false, x = false;
    int prot = 0;
};

// Найти единственную область, целиком содержащую [addr, addr+len).
RangeInfo findRange(uintptr_t addr, size_t len);

// --- Память -----------------------------------------------------------------

// Прочитать len байт. false + lastError при нечитаемом/незамапленном адресе.
bool readMem(uintptr_t addr, uint8_t* out, size_t len);

// Записать байты: при необходимости страницы временно переводятся в RW
// (без X — одновременные RWX запрещены W^X-политикой Android 10+), после записи
// права восстанавливаются, для исполняемых областей делается
// __builtin___clear_cache(addr, addr+len).
bool writeMem(uintptr_t addr, const uint8_t* data, size_t len);

// Внутренняя запись уже провалидированного диапазона (используется хуками):
// тот же mprotect + memcpy + clear_cache, без повторной проверки maps.
bool writeRawBytes(uintptr_t addr, const uint8_t* data, size_t len);

// --- Сигнатуры --------------------------------------------------------------

struct PatternByte {
    uint8_t value = 0;
    bool wildcard = false;
};
using Pattern = std::vector<PatternByte>;

// Парсит "48 8B ?? C3" (токены через пробел, "?" или "??" — wildcard).
// false + error при плохом формате.
bool parsePattern(const char* text, Pattern& out, std::string& error);

// Сканировать конкретный диапазон памяти.
uintptr_t findPatternInRange(uintptr_t start, size_t len, const Pattern& pattern);

// Сканировать все читаемые области модуля (path содержит moduleName; nullptr/"" —
// все области процесса). occurrence: 0 — первый встречный. Если moduleBaseOut
// задан — туда пишется база первого подходящего маппинга модуля.
uintptr_t findPatternInModule(const char* moduleName, const Pattern& pattern, int occurrence,
                              uintptr_t* moduleBaseOut = nullptr);

// База первой области модуля (для логов/оффсетов), 0 если не найден.
uintptr_t moduleBase(const char* moduleName);

// --- Inline-хуки ------------------------------------------------------------

bool isHooked(uintptr_t target);

// Установить хук: trampoline = скопированный пролог + переход обратно.
// false + lastError, если target уже хукнут, не исполняем или пролог
// содержит непереносимые PC-relative инструкции (см. README модуля).
bool installHook(uintptr_t target, uintptr_t replacement);

// Снять хук: восстановить оригинальные байты, освободить trampoline.
bool removeHook(uintptr_t target);

// Адрес trampoline (оригинальная функция, callable как обычная) или 0.
uintptr_t hookTrampoline(uintptr_t target);

// --- Демонстрационная целевая функция ----------------------------------------
// Обычная (не naked) функция memhook_demo_target(int): volatile-буфер на стеке,
// сумма = x + 41. Её настоящий пролог (>= patchSize байт, без PC-relative
// инструкций в начале) используется в демо для inline-хука; replacement
// возвращает x + 1000. Никаких asm-заглушек: код цели — обычный C++.
uintptr_t demoTargetAddress();
uintptr_t demoReplacementAddress();

}  // namespace memhook

// --- C API (snake_case, как в ТЗ) -------------------------------------------

extern "C" {

// module_name == nullptr/"" — искать по всем читаемым областям процесса.
uintptr_t find_pattern(const char* pattern, const char* module_name, int occurrence);
uintptr_t find_pattern_in_range(uintptr_t start, size_t len, const char* pattern);
bool read_mem(uintptr_t addr, uint8_t* out, size_t len);
bool write_mem(uintptr_t addr, const uint8_t* data, size_t len);
bool install_hook(uintptr_t target, uintptr_t replacement);
bool remove_hook(uintptr_t target);
uintptr_t get_hook_trampoline(uintptr_t target);
const char* memhook_last_error();

}  // extern "C"
