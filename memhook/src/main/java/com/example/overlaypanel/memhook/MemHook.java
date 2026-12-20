package com.example.overlaypanel.memhook;

import android.util.Log;

import java.util.Locale;

/**
 * JNI-обёртка над native-агентом патчинга памяти своего процесса
 * ({@code libmemhook.so}, см. {@code memhook/README.md}).
 *
 * <p>Соответствие C API ({@code memhook.hpp}): {@code find_pattern -> findPattern},
 * {@code read_mem -> readMem}, {@code write_mem -> writeMem},
 * {@code install_hook -> installHook}, {@code remove_hook -> removeHook}.</p>
 *
 * <p>Операции валидируются по {@code /proc/self/maps} в нативе: битый адрес,
 * нечитаемая/неисполняемая область или неподдерживаемый пролог для хука —
 * это {@code false}/{@code 0} + текст в {@link #lastError()}, а не краш процесса.
 * Все операции логируются в нативе (logcat, тег {@code MemHook}) и на Java-стороне.</p>
 */
public final class MemHook {

    private static final String TAG = "MemHook";

    static {
        System.loadLibrary("memhook");
    }

    private MemHook() {
    }

    // --- Поиск сигнатур ------------------------------------------------------------

    /**
     * Найти паттерн вида {@code "48 8B ?? C3"} ({@code ?}/{@code ??} — wildcard).
     *
     * @param moduleName подстрока пути либы из maps (напр. {@code "libmemhook.so"});
     *                   {@code null}/"" — искать по всем читаемым областям процесса
     * @param occurrence какое по счёту вхождение вернуть: 0 — первое
     * @return адрес или 0, если не найден
     */
    public static long findPattern(String moduleName, String pattern, int occurrence) {
        long addr = nativeFindPattern(pattern, moduleName, occurrence);
        Log.i(TAG, String.format(Locale.US,
                "findPattern(module=%s, pattern='%s', occ=%d) -> 0x%x",
                moduleName, pattern, occurrence, addr));
        if (addr == 0) Log.w(TAG, "findPattern failed: " + lastError());
        return addr;
    }

    /** Первое вхождение паттерна в указанной области памяти. */
    public static long findPatternInRange(long start, long length, String pattern) {
        long addr = nativeFindPatternInRange(start, length, pattern);
        Log.i(TAG, String.format(Locale.US,
                "findPatternInRange(start=0x%x, len=%d) -> 0x%x", start, length, addr));
        if (addr == 0) Log.w(TAG, "findPatternInRange failed: " + lastError());
        return addr;
    }

    /** Базовый адрес первой области модуля в maps, 0 если модуль не найден. */
    public static long moduleBase(String moduleName) {
        long base = nativeModuleBase(moduleName);
        Log.i(TAG, String.format(Locale.US, "moduleBase(%s) -> 0x%x", moduleName, base));
        return base;
    }

    // --- Чтение/запись памяти --------------------------------------------------------

    /**
     * Прочитать {@code length} байт по адресу.
     *
     * @throws IllegalStateException если диапазон не в читаемой области процесса
     *         (деталь — в {@link #lastError()})
     */
    public static byte[] readMem(long address, int length) {
        byte[] data = nativeReadMem(address, length);
        if (data == null) {
            String error = lastError();
            Log.w(TAG, String.format(Locale.US,
                    "readMem(0x%x, %d) failed: %s", address, length, error));
            throw new IllegalStateException("readMem failed at 0x"
                    + Long.toHexString(address) + ": " + error);
        }
        Log.i(TAG, String.format(Locale.US, "readMem(0x%x, %d) ok", address, length));
        return data;
    }

    /**
     * Записать байты по адресу. Натив при необходимости временно переводит
     * страницы в RW через mprotect, после записи восстанавливает права
     * и сбрасывает кэш инструкций ({@code __builtin___clear_cache}).
     *
     * @return true при успехе; при false деталь — в {@link #lastError()}
     */
    public static boolean writeMem(long address, byte[] data) {
        boolean ok = nativeWriteMem(address, data);
        Log.i(TAG, String.format(Locale.US, "writeMem(0x%x, %d bytes) -> %s",
                address, data != null ? data.length : -1, ok));
        if (!ok) Log.w(TAG, "writeMem failed: " + lastError());
        return ok;
    }

    // --- Inline-хуки ------------------------------------------------------------------

    /**
     * Установить inline-хук: пролог функции по адресу {@code target} сохраняется
     * в trampoline, в начало пишется переход на {@code replacement}.
     * Поддерживается на arm64-v8a и x86_64.
     *
     * @return true при успехе; при false деталь — в {@link #lastError()}
     */
    public static boolean installHook(long target, long replacement) {
        boolean ok = nativeInstallHook(target, replacement);
        Log.i(TAG, String.format(Locale.US,
                "installHook(target=0x%x, replacement=0x%x) -> %s", target, replacement, ok));
        if (!ok) Log.w(TAG, "installHook failed: " + lastError());
        return ok;
    }

    /**
     * Снять ранее установленный хук: вернуть оригинальные байты, освободить trampoline.
     *
     * @return true при успехе; при false деталь — в {@link #lastError()}
     */
    public static boolean removeHook(long target) {
        boolean ok = nativeRemoveHook(target);
        Log.i(TAG, String.format(Locale.US, "removeHook(0x%x) -> %s", target, ok));
        if (!ok) Log.w(TAG, "removeHook failed: " + lastError());
        return ok;
    }

    /**
     * Адрес trampoline хука: через него можно вызвать оригинал целевой
     * функции как обычную. 0, если хук не установлен.
     */
    public static long hookTrampoline(long target) {
        return nativeHookTrampoline(target);
    }

    public static boolean isHooked(long target) {
        return nativeIsHooked(target);
    }

    /** Последняя ошибка native-агента (пустая строка, если её не было). */
    public static String lastError() {
        String error = nativeLastError();
        return error != null ? error : "";
    }

    // --- Тестовая заглушка (демонстрация сценария из ТЗ) ------------------------------

    /** Адрес своей функции-заглушки {@code memhook_test_stub(int)} в libmemhook.so. */
    public static long testStubAddress() {
        return nativeTestStubAddress();
    }

    /** Адрес replacement: {@code memhook_test_stub_replacement(int)} (x + 1000). */
    public static long testStubReplacementAddress() {
        return nativeTestStubReplacementAddress();
    }

    /** Сигнатура пролога заглушки для {@link #findPattern} под текущую ABI. */
    public static String testStubPattern() {
        return nativeTestStubPattern();
    }

    /**
     * Вызвать функцию-заглушку (или trampoline/оригинал) по адресу как
     * {@code int fn(int)}. Нужен, чтобы Java/Kotlin-код мог выполнить
     * перехваченную нативную функцию без ручного JNI на каждый адрес.
     */
    public static int callTestStub(long functionAddress, int x) {
        return nativeCallTestStub(functionAddress, x);
    }

    // --- JNI (реализации: jni_bridge.cpp, имена обязаны совпадать) ---------------------

    private static native long nativeFindPattern(String pattern, String moduleName, int occurrence);

    private static native long nativeFindPatternInRange(long start, long length, String pattern);

    private static native byte[] nativeReadMem(long address, long length);

    private static native boolean nativeWriteMem(long address, byte[] data);

    private static native boolean nativeInstallHook(long target, long replacement);

    private static native boolean nativeRemoveHook(long target);

    private static native long nativeHookTrampoline(long target);

    private static native boolean nativeIsHooked(long target);

    private static native long nativeModuleBase(String moduleName);

    private static native String nativeLastError();

    private static native long nativeTestStubAddress();

    private static native long nativeTestStubReplacementAddress();

    private static native String nativeTestStubPattern();

    private static native int nativeCallTestStub(long functionAddress, int x);
}
