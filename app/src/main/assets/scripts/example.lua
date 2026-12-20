-- example.lua — демонстрация хост-API Lua-рантайма (модуль lua-runtime).
--
-- Что делает:
--   1. находит первую маппинг-область своей библиотеки в /proc/self/maps
--      (host.find_module / host.module_base);
--   2. читает 4 байта по адресу (host.read_bytes) и выводит их в hex;
--   3. читает те же 4 байта как u32 (host.read_u32);
--   4. записывает байты/u32 обратно (host.write_bytes / host.write_u32)
--      и проверяет, что значение не изменилось;
--   5. делает round-trip через host.patch_hex(addr, "DE AD BE EF").
--
-- Обратите внимание: host.read_bytes/write_* валидируются по /proc/self/maps
-- в нативном коде. Запись в read-only область автоматически делается через
-- временный mprotect(RW) с восстановлением прав, а адрес вне любой области
-- даёт Lua-ошибку (её можно поймать через pcall), а не краш процесса.
-- Чтобы адрес был не "от балды", он берётся из maps — так же в реальном
-- скрипте адрес берётся из хоста (например, по оффсету от module_base).

local function hex(bytes)
    -- "ABCD" -> "41 42 43 44"
    return (bytes:gsub(".", function(c)
        return string.format("%02X ", string.byte(c))
    end)):gsub("%s+$", "")
end

-- 1) Поиск области в /proc/self/maps
local map = host.find_module("liboverlaylua.so")
if not map then
    print("FAIL: liboverlaylua.so не найдена в /proc/self/maps")
    return
end
print(string.format("maps: first=0x%X last=0x%X size=0x%X perm=%s path=%s",
    map.first, map.last, map.size, map.perm, map.path))

local base = host.module_base("liboverlaylua.so")
print(string.format("module_base = 0x%X (совпадает с first: %s)", base, base == map.first))

-- Адрес: вторая страница модуля (как правило, начало r-x сегмента с кодом).
-- Байты ниже записываются ОБРАТНО те же самые, поэтому временный mprotect(RW)
-- в нативе и восстановление прав проходят без последствий для кода.
local addr = base + 0x1000

-- 2) Прочитать 4 байта и вывести hex
local before = host.read_bytes(addr, 4)
print(string.format("read_bytes(0x%X, 4) = %s", addr, hex(before)))

-- 3) Прочитать те же байты как unsigned 32-bit
local value32 = host.read_u32(addr)
print(string.format("read_u32(0x%X) = 0x%08X (%d)", addr, value32, value32))

-- Для сравнения: тот же результат через mem (алиас host) и побитовый сборок из байт
local b1, b2, b3, b4 = before:byte(1, 4)
local manual = b1 + b2 * 0x100 + b3 * 0x10000 + b4 * 0x1000000
print("mem.read_u32 matches bytes:", mem.read_u32(addr) == manual)

-- 4) Записать обратно и проверить
host.write_bytes(addr, before)
assert(host.read_bytes(addr, 4) == before, "round-trip bytes mismatch")

host.write_u32(addr, value32)
assert(host.read_u32(addr) == value32, "round-trip u32 mismatch")
print("write back OK: значение не изменилось")

-- 5) Патч байтов hex-строкой (round-trip: пишем те же байты)
local as_hex = (before:gsub(".", function(c)
    return string.format("%02X", string.byte(c))
end))
host.patch_hex(addr, as_hex)
assert(host.read_bytes(addr, 4) == before, "patch_hex round-trip mismatch")
print("patch_hex round-trip OK:", as_hex)

-- Дополнительно: сырой /proc/self/maps одной строкой (первые 200 символов)
-- print(host.maps_text():sub(1, 200))

-- host.call (вызов функции по адресу) в примере не используется:
-- безопасный адрес функции в процессе хоста из Lua без хост-подсказки не получить.
-- Синтаксис такой:
--   local ret_x0, ret_d0 = host.call(fn_addr, {arg0_int, arg1_int}, {arg0_double})
--   local ret_x0 = host.call_i(fn_addr, arg0_int, arg1_int)
-- Работает на arm64-v8a и x86_64; адрес должен лежать в исполняемой области.

print("example.lua finished OK")
