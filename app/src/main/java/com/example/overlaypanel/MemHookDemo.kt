package com.example.overlaypanel

import android.util.Log
import com.example.overlaypanel.memhook.MemHook

/**
 * Тестовый сценарий модуля memhook (вызов из Kotlin):
 * перехватить inline-хуком обычную функцию из libmemhook.so
 * и вернуть из неё изменённый результат.
 *
 * Цель в native-коде — обычная C++-функция (без asm-заглушек):
 * `memhook_demo_target(x) = x + 41` (volatile-буфер на стеке),
 * replacement: `memhook_demo_replacement(x) = x + 1000`.
 *
 * Ожидаемый ход: target(1)=42 -> installHook -> target(1)=1001,
 * trampoline(1)=42 (оригинал через сохранённый пролог) -> removeHook -> target(1)=42.
 * Всё логируется в logcat (теги MemHook / MemHookDemo), метод возвращает текстовый отчёт.
 */
object MemHookDemo {

    private const val TAG = "MemHookDemo"

    fun run(): String {
        val lines = mutableListOf<String>()

        fun log(message: String) {
            Log.i(TAG, message)
            lines += message
        }

        fun hex(address: Long): String = "0x" + address.toString(16)

        val target = MemHook.demoTargetAddress()
        val replacement = MemHook.demoReplacementAddress()
        log("demo target      = ${hex(target)}")
        log("demo replacement = ${hex(replacement)}")

        // 1) Поиск сигнатуры в памяти библиотеки (по /proc/self/maps):
        //    ищем ASCII-строку "MemHook" (лог-тег либы) в её же областях.
        val tagPattern = "MemHook".toByteArray(Charsets.US_ASCII)
            .joinToString(" ") { "%02X".format(it.toInt() and 0xFF) }
        // readMem бросает IllegalStateException при плохом адресе: этот шаг
        // проверки не должен ронять всё демо до хука (пишем tagOk=false).
        var tagAddr = 0L
        val tagOk = try {
            tagAddr = MemHook.findPattern("libmemhook.so", tagPattern, 0)
            tagAddr != 0L &&
                String(MemHook.readMem(tagAddr, 7), Charsets.US_ASCII) == "MemHook"
        } catch (t: Throwable) {
            log("find_pattern/readMem step failed: ${t.message}")
            false
        }
        log("find_pattern(libmemhook.so, 'MemHook') = ${hex(tagAddr)} (verified=$tagOk)")

        // 2) read_mem: прочитать первые 16 байт пролога цели и показать hex.
        val prologue = MemHook.readMem(target, 16)
        val prologueHex = prologue.joinToString(" ") { "%02X".format(it.toInt() and 0xFF) }
        log("prologue bytes   = $prologueHex")

        // 3) Поведение до хука: x + 41.
        val before = MemHook.callIntFunction(target, 1)
        log("target(1) before hook = $before (expected 42)")

        // 4) Inline-хук: пролог сохраняется в trampoline, в target ставится переход.
        check(MemHook.installHook(target, replacement)) {
            "installHook failed: ${MemHook.lastError()}"
        }
        val trampoline = MemHook.hookTrampoline(target)
        log("hook installed; trampoline = ${hex(trampoline)}")

        // 5) После хука target() — это уже replacement: x + 1000.
        val after = MemHook.callIntFunction(target, 1)
        log("target(1) after hook  = $after (expected 1001)")

        // 6) Оригинал через trampoline (сохранённый пролог + переход обратно).
        val original = MemHook.callIntFunction(trampoline, 1)
        log("trampoline(1)       = $original (expected 42, original behaviour)")

        // 7) Снять хук: оригинальные байты восстанавливаются.
        check(MemHook.removeHook(target)) {
            "removeHook failed: ${MemHook.lastError()}"
        }
        val restored = MemHook.callIntFunction(target, 1)
        log("target(1) after remove = $restored (expected 42)")

        val passed = tagOk && before == 42 && after == 1001 &&
            original == 42 && restored == 42 && !MemHook.isHooked(target)
        log(if (passed) "MEMHOOK DEMO: PASS" else "MEMHOOK DEMO: FAIL")
        return lines.joinToString("\n")
    }
}
