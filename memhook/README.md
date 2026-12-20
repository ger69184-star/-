# memhook — патчинг памяти своего процесса и inline-хуки (Android NDK)

Native-агент на C++ над собственным процессом приложения:
`mprotect` + запись байтов + сброс кэша инструкций, поиск сигнатур
в `/proc/self/maps` и в памяти библиотек, inline-хуки с trampoline.

Подключён в приложение как `implementation(project(":memhook"))`.

## Файлы модуля

| Путь | Что внутри |
|---|---|
| `memhook/build.gradle.kts` | Library-модуль: namespace `com.example.overlaypanel.memhook`, minSdk 29, compileSdk 34, abiFilters `arm64-v8a`, `armeabi-v7a`, `x86_64`, CMake 3.22.1 |
| `memhook/src/main/cpp/CMakeLists.txt` | `libmemhook.so` из `memory_ops.cpp` + `inline_hook.cpp` + `jni_bridge.cpp`, линк с `log` |
| `memhook/src/main/cpp/memhook.hpp` | Публичный API: C++ (`memhook::`) и C (`find_pattern`, `read_mem`, ...) |
| `memhook/src/main/cpp/memory_ops.cpp` | maps-парсер, `readMem/writeMem` (mprotect→memcpy→restore→`__builtin___clear_cache`), поиск сигнатур, C API |
| `memhook/src/main/cpp/inline_hook.cpp` | Inline-хуки (arm64/x86_64), trampoline, демонстрационная целевая функция |
| `memhook/src/main/cpp/jni_bridge.cpp` | JNI к `MemHook.java` |
| `memhook/src/main/java/com/example/overlaypanel/memhook/MemHook.java` | Java-обёртка: `findPattern/readMem/writeMem/installHook/removeHook/...`, логирование |
| `app/src/main/java/com/example/overlaypanel/MemHookDemo.kt` | Пример вызова из Kotlin + тестовый сценарий (кнопка на главном экране приложения) |

## API

### C++ / C

```cpp
#include "memhook.hpp"

memhook::Pattern pat; std::string err;
memhook::parsePattern("48 8B ?? C3", pat, err);              // "?" и "??" — wildcard
uintptr_t addr = memhook::findPatternInModule("libfoo.so", pat, 0);
uintptr_t addr2 = find_pattern("48 8B ?? C3", "libfoo.so", 0);   // C API, то же самое
uintptr_t addr3 = find_pattern_in_range(start, len, "DE AD ?? EF");

uint8_t buf[32];
if (memhook::readMem(addr, buf, sizeof(buf))) { /* ... */ }       // read_mem(...)
if (memhook::writeMem(addr, patch, patchLen)) { /* ... */ }       // write_mem(...)

memhook::installHook(target, replacement);   // install_hook(...)
uintptr_t orig = memhook::hookTrampoline(target);  // оригинал как обычная функция
memhook::removeHook(target);                 // remove_hook(...): байты восстановлены
```

### Java/Kotlin

```kotlin
import com.example.overlaypanel.memhook.MemHook

val addr = MemHook.findPattern("libmemhook.so", MemHook.demoTargetAddress() /* адрес — нативно, паттерн не нужен */, 0)
val prologue = MemHook.readMem(addr, 16)              // ByteArray, IllegalStateException при ошибке адреса
val ok = MemHook.writeMem(addr, prologue)             // mprotect + memcpy + clear_cache
val hooked = MemHook.installHook(stub, replacement)   // false + MemHook.lastError() при отказе
val original: (Int) -> Int = { x -> MemHook.callIntFunction(MemHook.hookTrampoline(stub), x) }
MemHook.removeHook(stub)
```

Все операции валидируются по `/proc/self/maps` и логируются
(logcat, тег `MemHook`): битый адрес, нечитаемая/неисполняемая область,
повторная установка хука и т.п. — это `false`/`0` + `lastError()`, не краш.

## Как работает запись и хук

`writeMem`: диапазон → одна maps-область → если область не writable,
страницы временно `mprotect(RW|X)` → `memcpy` → восстановление прав →
`__builtin___clear_cache(begin, end)` (на x86 это no-op, на ARM — сброс I-cache).

Inline-хук:

```
target:    [patch: переход на replacement]   [остаток оригинала ...]
trampoline (mmap RWX): [пролог оригинала] [переход в target+copied]
replacement: вызывается вместо оригинала; оригинал — через trampoline
```

- arm64: patch 16 байт — `ldr x16,#8; br x16; .quad replacement`; копируются 4 инструкции
- x86_64: patch 13 байт — `movabs r11, imm64; jmp r11` (r11 — не аргументный регистр);
  длина инструкций пролога определяется консервативным декодером
- `removeHook` пишет обратно сохранённые байты и освобождает trampoline

## Тестовый сценарий

В `libmemhook.so` скомпилирована своя заглушка (naked, с NOP-прологом ≥16 байт):

```cpp
int memhook_demo_target(int x) { return x + 41; }  // обычный C++, volatile-буфер                  // оригинал
int memhook_demo_replacement(int x) { return x + 1000; }    // replacement хука
```

`MemHookDemo.kt` (кнопка «MemHook: тест inline-хука») выполняет:
`find_pattern` пролога в своей либе → `read_mem` → `stub(1)=42` →
`install_hook` → `stub(1)=1001` → `trampoline(1)=42` (оригинал) →
`remove_hook` → `stub(1)=42`. Итог — `MEMHOOK DEMO: PASS` в логе/статусе.

## Ограничения

- Хуки: только `arm64-v8a` и `x86_64` (`armeabi-v7a` — find/read/write работают, хук откажет).
- Пролог цели не должен содержать PC-relative инструкций в первых patchSize байтах
  (adr/adrp/B/BL/literal-load на arm64; относительные ветвления и RIP-relative на x86_64) —
  установка завершится ошибкой, а не порчей кода. Частые прологи вида
  `stp x29,x30,...; mov x29,sp; sub sp,...` / `push rbp; mov rbp,rsp; sub rsp,...` подходят.
- Функция не должна заканчиваться (`ret`) внутри окна патча — иначе патч залезет
  в соседний код; это тоже отказ с ошибкой.
- Патч пишется одним `memcpy` под mprotect без остановки других потоков:
  не патчить код, который параллельно исполняется другими тредами.
- Диапазон каждой операции должен целиком лежать в одной maps-области.

## Сборка

```bash
./gradlew :app:assembleDebug
```

Нужны JDK 17, Android SDK 34, NDK и CMake 3.22.1.
