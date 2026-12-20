package com.example.overlaypanel

import android.util.Log
import com.example.overlaypanel.memhook.MemHook

/**
 * Тестовый сценарий модуля memhook (вызов из Kotlin):
 * перехватить inline-хуком свою же функцию-заглушку из libmemhook.so
 * и вернуть из неё изменённый результат.
 *
 * Заглушка в native-коде: `memhook_test_stub(x) = x + 41` (с NOP-прологом >= 16 байт),
 * replacement: `memhook_test_stub_replacement(x) = x + 1000`.
 *
 * Ожидаемый ход: stub(1)=42 -> installHook -> stub(1)=1001,
 * trampoline(1)=42 (оригинал через сохранённый пролог) -> removeHook -> stub(1)=42.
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

        val stub = MemHook.testStubAddress()
        val replacement = MemHook.testStubReplacementAddress()
        log("test stub        = ${hex(stub)}")
        log("test replacement = ${hex(replacement)}")

        // 1) Поиск сигнатуры пролога заглушки в памяти библиотеки (по /proc/self/maps).
        //    NOP-пролог может сливаться с NOP-выравниванием соседних функций,
        //    поэтому просматриваем несколько вхождений до точного совпадения.
        val pattern = MemHook.testStubPattern()
        var found = 0L
        var occurrence = 0
        while (occurrence < 64) {
            val hit = MemHook.findPattern("libmemhook.so", pattern, occurrence)
            if (hit == 0L || hit == stub) {
                found = hit
                break
            }
            occurrence++
        }
        log("find_pattern(libmemhook.so, stub-prologue) = ${hex(found)} " +
            "at occurrence $occurrence (match=${found == stub})")

        // 2) read_mem: прочитать первые 16 байт пролога и показать hex.
        val prologue = MemHook.readMem(stub, 16)
        val prologueHex = prologue.joinToString(" ") { "%02X".format(it.toInt() and 0xFF) }
        log("prologue bytes   = $prologueHex")

        // 3) Поведение до хука: x + 41.
        val before = MemHook.callTestStub(stub, 1)
        log("stub(1) before hook = $before (expected 42)")

        // 4) Inline-хук: пролог сохраняется в trampoline, в stub ставится переход.
        check(MemHook.installHook(stub, replacement)) {
            "installHook failed: ${MemHook.lastError()}"
        }
        val trampoline = MemHook.hookTrampoline(stub)
        log("hook installed; trampoline = ${hex(trampoline)}")

        // 5) После хука stub() — это уже replacement: x + 1000.
        val after = MemHook.callTestStub(stub, 1)
        log("stub(1) after hook  = $after (expected 1001)")

        // 6) Оригинал через trampoline (сохранённый пролог + переход обратно).
        val original = MemHook.callTestStub(trampoline, 1)
        log("trampoline(1)       = $original (expected 42, original behaviour)")

        // 7) Снять хук: оригинальные байты восстанавливаются.
        check(MemHook.removeHook(stub)) {
            "removeHook failed: ${MemHook.lastError()}"
        }
        val restored = MemHook.callTestStub(stub, 1)
        log("stub(1) after remove = $restored (expected 42)")

        val passed = found == stub && before == 42 && after == 1001 &&
            original == 42 && restored == 42 && !MemHook.isHooked(stub)
        log(if (passed) "MEMHOOK DEMO: PASS" else "MEMHOOK DEMO: FAIL")
        return lines.joinToString("\n")
    }
}
