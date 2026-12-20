# lua-runtime — встраиваемый Lua 5.4.6 для Android (NDK/JNI)

Android-библиотечный модуль над нативным Lua 5.4.6 (исходники Lua завендорены
в `src/main/cpp/lua/`, лицензия MIT — см. `lua/README.upstream.md`). Подключён
в приложение как `implementation(project(":lua-runtime"))`
(см. `settings.gradle.kts` и `app/build.gradle.kts`).

## Файлы модуля

| Путь | Что внутри |
|---|---|
| `lua-runtime/build.gradle.kts` | Library-модуль: namespace `com.example.overlaypanel.lua`, minSdk 29, compileSdk 34, abiFilters `arm64-v8a`, `armeabi-v7a`, `x86_64`, CMake 3.22.1 |
| `lua-runtime/src/main/cpp/CMakeLists.txt` | Сборка `liboverlaylua.so`: Lua 5.4.6 (без `lua.c/luac.c/lio/los/loadlib`) + `lua_bridge.cpp`, `LUA_USE_POSIX`, линк с `log` |
| `lua-runtime/src/main/cpp/lua.hpp` | C++-обёртка Lua (как в официальном дистрибутиве; в git-репозитории lua/lua её нет) |
| `lua-runtime/src/main/cpp/lua_bridge.cpp` | JNI-мост: песочница, хост-API (`host`/`mem`), `/proc/self/maps`, вызов функций, лимиты времени/памяти, лог |
| `lua-runtime/src/main/cpp/lua/*.c`, `*.h` | Исходники Lua 5.4.6 (vendored, собираются CMake) |
| `lua-runtime/src/main/java/com/example/overlaypanel/lua/LuaRuntime.java` | Java-обёртка: создание/закрытие рантайма, `runFile`, `runString`, лимиты, `LogListener`, `RunResult` |
| `lua-runtime/src/main/java/com/example/overlaypanel/lua/LuaScriptManager.java` | Копирование `assets/scripts/*.lua` в `filesDir/scripts/`, список и запуск скриптов по имени |
| `app/src/main/assets/scripts/example.lua` | Пример: найти модуль в maps, прочитать 4 байта, hex-вывод, записать обратно, round-trip через `patch_hex` |

## Java API (кратко)

```java
// Вывод скрипта (print/host.log) — сюда; по умолчанию только logcat (тег LuaRuntime)
LuaRuntime.LogListener listener = line -> Log.i("LuaRuntime", line);

try (LuaRuntime rt = new LuaRuntime(listener, 2000 /*ms*/, 32L * 1024 * 1024 /*mem limit*/)) {
    LuaRuntime.RunResult r = rt.runFile(new File(scriptsDir, "example.lua"));
    // или: rt.runString("print(host.version())", "myscript.lua");
    if (!r.success) Log.e("LuaRuntime", "script error: " + r.error);  // ошибка с traceback
}
// Удобный путь из приложения:
LuaRuntime.RunResult r = LuaScriptManager.runScript(context, "example.lua", listener);
```

Ошибка скрипта **никогда не бросается исключением и не роняет приложение**:
`runFile/runString` возвращают `RunResult{success, error}` (`error == null` при успехе).
Закрытый рантайм (`close()`/`AutoCloseable`) наоборот бросает `IllegalStateException` —
это уже ошибка вызывающего кода, а не скрипта.

Скрипты берутся из папки приложения `filesDir/scripts/`:
`LuaScriptManager.copyAssetScripts(ctx)` копирует туда `assets/scripts/*.lua`
(перезапись — только если размер ассета изменился), дальше файлы можно править
прямо в папке приложения без пересборки APK.

## Lua API: таблица `host` (алиас `mem` — та же таблица)

Адреса — `string.format`-совместимые целые числа (Lua integer, 64 бит);
адреса выше `INT64_MAX` передаются битово и в нативе интерпретируются как `uintptr_t`.
Все операции с памятью сначала валидируются по `/proc/self/maps` (см. «Песочница»),
битый адрес — Lua-ошибка, которую можно ловить `pcall`-ом в самом скрипте.

### Чтение памяти

```lua
host.read_u8(addr)   host.read_u16(addr)   host.read_u32(addr)   host.read_u64(addr)
host.read_i8(addr)   host.read_i16(addr)   host.read_i32(addr)   host.read_i64(addr)
host.read_f32(addr)  host.read_f64(addr)
host.read_bytes(addr, n)  --> string длиной n (0..16 МБ), байты как есть
```

### Запись и патч байтов

```lua
host.write_u8(addr, v)  host.write_u16(addr, v)  host.write_u32(addr, v)  host.write_u64(addr, v)
host.write_i32(addr, v) host.write_i64(addr, v)
host.write_f32(addr, v) host.write_f64(addr, v)
host.write_bytes(addr, "строка")   -- патч произвольными байтами (алиас: host.patch)
host.patch(addr, "строка")
host.patch_hex(addr, "DE AD BE EF")  -- патч hex-строкой (пробелы допустимы, макс. 1 МБ)
```

Запись в read-only область: натив временно делает `mprotect(RW[,X])` на
страницы диапазона, пишет и возвращает исходные права — поэтому можно патчить
и кодовые страницы (как `patch_hex` в примере), без SIGSEGV.

### Вызов функции по адресу

```lua
local ret_x0, ret_d0 = host.call(fn_addr, {int_arg0, int_arg1}, {double_arg0})
local ret_x0 = host.call_i(fn_addr, a, b)  -- удобная форма: только целые аргументы
```

AAPCS64 (`arm64-v8a`) / System V (`x86_64`): до 8 целочисленных аргументов
и до 8 `double`. Возвращаются `x0/rax` и `d0/xmm0` (вторая величина — для
функций, возвращающих `double`/`float`). На `armeabi-v7a` вызов не реализован
и вернёт Lua-ошибку. Перед вызовом натив проверяет, что адрес лежит в
исполняемой (`x`) области maps, иначе — Lua-ошибка, а не прыжок в никуда.
Внимание: вызываемая функция выполняется с правами процесса —
это осознанная часть хост-API, обычная песочница такого не даёт.

### /proc/self/maps из Lua

```lua
host.maps_text()            --> string: сырое содержимое /proc/self/maps
local all = host.maps()     --> array записей:
                              --   {first, last (exclusive, как в файле), size, offset,
                              --    perm="rwxp", dev="fd:01", inode, path, r, w, x}
local m = host.find_module("liboverlaylua.so")  --> первая запись, чей path содержит подстроку, или nil
local base = host.module_base("liboverlaylua.so") --> m.first или nil
```

### Прочее

```lua
print(...)        -- в лог (logcat / LogListener), аргументы — через tostring, разделитель \t
host.log(msg)     -- то же, одна строка
host.version()    --> "Lua 5.4.6 (overlaylua, sandboxed host API)"
```

## Песочница

- **Библиотеки**: открыты только `_G` (урезанный), `table`, `string`, `math`, `utf8`.
  Нет `io`, `os`, `package`, `debug`, нет `require`, `dofile`, `loadfile`, `load` —
  системных вызовов и доступа к ФС из скрипта нет (кроме специально выданного
  хост-API). Чанки грузятся только в текстовом режиме (`luaL_load*x(..., "t")`) —
  байткод запрещён. Каждый запуск выполняется в **свежей** `_ENV`
  (глобалы одного скрипта не протекают в следующий).
- **Лимит времени**: `lua_sethook(LUA_MASKCOUNT)` раз в 5000 инструкций сверяется
  с wall-clock дедлайном (`timeoutMs` из Java, по умолчанию 2000 мс, `<=0` — без лимита) —
  бесконечный `while true do end` прерывается Lua-ошибкой `"script timeout: ..."`.
- **Лимит памяти**: собственный аллокатор Lua считает живые байты (по
  `malloc_usable_size`) и выше лимита (`memLimit`, по умолчанию 32 МБ, `<=0` — без лимита)
  возвращает NULL — Lua бросает штатную `not enough memory` ошибку.
- **Вывод — только в лог**: `print` переопределён и уходит через JNI в Java
  (`LuaRuntime.onLuaLog` → `LogListener` или logcat).
- **Память валидируется по maps**: адрес `0`, выход за пределы одной области,
  чтение из нечитаемой области, вызов из неисполняемой — всё это Lua-ошибки
  (`luaL_error`), ловятся `pcall` в скрипте и не роняют процесс. (Реальный SIGSEGV
  возможен, только если сама целевая область «развалится» между проверкой и доступом —
  в рамках одного процесса-хоста это не происходит.)
- **Ошибки без падений**: загрузка и исполнение обёрнуты в `pcall` с message-handler
  (`luaL_traceback`), ошибка копируется в Java-строку. JNI-точки входа дополнительно
  обёрнуты в `try/catch(...)`.

## Пример скрипта

`app/src/main/assets/scripts/example.lua` — в приложении запускается кнопкой
«Lua: выполнить example.lua» на главном экране (в фоновом потоке, вывод в logcat):

```lua
local function hex(bytes) ... end  -- "41 42 43 44"

local map = host.find_module("liboverlaylua.so")     -- /proc/self/maps
local addr = map.first + 0x1000
local before = host.read_bytes(addr, 4)               -- прочитать 4 байта
print(string.format("read_bytes(0x%X, 4) = %s", addr, hex(before)))
local value32 = host.read_u32(addr)
print(string.format("read_u32 = 0x%08X", value32))
host.write_bytes(addr, before)                        -- записать обратно
assert(host.read_bytes(addr, 4) == before)
host.patch_hex(addr, as_hex)                          -- round-trip патчем
```

## Сборка

```bash
./gradlew :app:assembleDebug   # модуль собирается как зависимость :app
```

Нужны JDK 17, Android SDK 34 и NDK + CMake 3.22.1 (Android Studio поставит
их через SDK Manager). Выход — `liboverlaylua.so` в APK/AAB для
`arm64-v8a`, `armeabi-v7a`, `x86_64`.

## Ограничения

- `host.call` — только `arm64-v8a` и `x86_64` (трамплины на чистом asm в `lua_bridge.cpp`).
- Диапазон памяти для одной операции должен целиком лежать в одной maps-области.
- Доступ к памяти — только к собственному процессу (`/proc/self/...`): чужой процесс
  этим API не трогается (для него нужен отдельный привилегированный хост).
