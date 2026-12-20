package com.example.overlaypanel.lua;

import android.util.Log;

import java.io.File;

/**
 * Обёртка над встроенным Lua 5.4.6 (нативная библиотека {@code liboverlaylua.so},
 * JNI-мост — {@code lua_bridge.cpp}).
 *
 * <p>Песочница: доступны только базовые библиотеки Lua (table/string/math/utf8),
 * нет io/os/package/debug, нет {@code require}/{@code dofile}/{@code load};
 * каждый запуск — в свежей _ENV. Действуют лимит времени (по умолчанию 2 с)
 * и лимит памяти интерпретатора (по умолчанию 32 МБ): скрипт, их превысивший,
 * получает обычную Lua-ошибку, а не роняет приложение. Весь {@code print()}
 * из скрипта уходит в {@link LogListener} (по умолчанию — в logcat с тегом
 * {@code LuaRuntime}).</p>
 *
 * <p>Lua-скриптам доступно хост-API (таблицы {@code host} и {@code mem} —
 * одна и та же таблица): чтение/запись памяти процесса по адресу, патч байтов,
 * вызов функции по адресу (arm64-v8a/x86_64), разбор {@code /proc/self/maps}.
 * Операции с памятью валидируются по maps в нативе: битый адрес — Lua-ошибка,
 * а не краш процесса.</p>
 *
 * <p>Один инстанс не потокобезопасен по Lua-состоянию: методы синхронизированы,
 * но {@link #close()} надо вызывать, когда рантайм больше не нужен.
 * Колбэк лога вызывается из потока, исполняющего скрипт, — реализация
 * слушателя должна быть потокобезопасной.</p>
 */
public final class LuaRuntime implements AutoCloseable {

    static {
        System.loadLibrary("overlaylua");
    }

    /** Куда уходит вывод скрипта ({@code print} / {@code host.log}). */
    public interface LogListener {
        void onLog(String line);
    }

    /** Результат запуска скрипта. {@code success == false} — скрипт упал с Lua-ошибкой. */
    public static final class RunResult {
        public final boolean success;
        /** Сообщение об ошибке (с трассой стека), либо null при успехе. */
        public final String error;

        public RunResult(boolean success, String error) {
            this.success = success;
            this.error = error;
        }

        public static RunResult failure(String error) {
            return new RunResult(false, error);
        }

        @Override
        public String toString() {
            return success ? "RunResult{ok}" : "RunResult{error=" + error + "}";
        }
    }

    public static final long DEFAULT_TIMEOUT_MS = 2000L;
    public static final long DEFAULT_MEMORY_LIMIT_BYTES = 32L * 1024L * 1024L;

    private static final String TAG = "LuaRuntime";

    private final LogListener logListener;
    private long nativePtr;  // 0 — уже закрыт

    /** Рантайм с лимитами по умолчанию, вывод — в logcat. */
    public LuaRuntime() {
        this(null, DEFAULT_TIMEOUT_MS, DEFAULT_MEMORY_LIMIT_BYTES);
    }

    /**
     * @param logListener куда направлять print() (null — только logcat)
     * @param timeoutMs   лимит времени одного запуска скрипта, мс (&lt;=0 — без лимита)
     * @param memoryLimitBytes лимит памяти Lua-состояния, байт (&lt;=0 — без лимита)
     */
    public LuaRuntime(LogListener logListener, long timeoutMs, long memoryLimitBytes) {
        this.logListener = logListener;
        this.nativePtr = nativeCreate(this, timeoutMs, memoryLimitBytes);
        if (nativePtr == 0) {
            throw new IllegalStateException(
                    "Lua init failed (out of memory or JNI callback not found)");
        }
    }

    /** Вызывается из натива для каждой строки вывода скрипта. Не переименовывать (JNI). */
    public void onLuaLog(String line) {
        if (logListener != null) {
            logListener.onLog(line);
        } else {
            Log.i(TAG, line);
        }
    }

    /** Выполнить .lua файл. Ошибка скрипта возвращается в результате, исключение не бросается. */
    public synchronized RunResult runFile(File script) {
        ensureOpen();
        if (script == null || !script.isFile()) {
            return RunResult.failure("script file not found: " + script);
        }
        String error = nativeRunFile(nativePtr, script.getAbsolutePath());
        return new RunResult(error == null, error);
    }

    /** Выполнить код из строки (chunkName виден в трейсах ошибок, напр. "myscript.lua"). */
    public synchronized RunResult runString(String code, String chunkName) {
        ensureOpen();
        if (code == null) return RunResult.failure("code is null");
        String error = nativeRunString(nativePtr, code, chunkName);
        return new RunResult(error == null, error);
    }

    /** Изменить лимиты времени/памяти для последующих запусков. */
    public synchronized void setLimits(long timeoutMs, long memoryLimitBytes) {
        ensureOpen();
        nativeSetLimits(nativePtr, timeoutMs, memoryLimitBytes);
    }

    /** Сколько памяти прямо сейчас занято Lua-состоянием (для диагностики). */
    public synchronized long memoryUsedBytes() {
        return nativePtr != 0 ? nativeMemUsed(nativePtr) : 0;
    }

    /** Версия интерпретатора, напр. "Lua 5.4.6 (overlaylua, sandboxed host API)". */
    public String version() {
        return nativeGetVersion(nativePtr);
    }

    public synchronized boolean isClosed() {
        return nativePtr == 0;
    }

    @Override
    public synchronized void close() {
        if (nativePtr != 0) {
            nativeDestroy(nativePtr);
            nativePtr = 0;
        }
    }

    private void ensureOpen() {
        if (nativePtr == 0) throw new IllegalStateException("LuaRuntime is closed");
    }

    // --- JNI (реализации: lua_bridge.cpp, имена обязаны совпадать) ---

    private native long nativeCreate(Object callback, long timeoutMs, long memoryLimitBytes);

    private native void nativeDestroy(long ptr);

    /** @return null при успехе, иначе текст Lua-ошибки с трейсом. */
    private native String nativeRunFile(long ptr, String path);

    /** @return null при успехе, иначе текст Lua-ошибки с трейсом. */
    private native String nativeRunString(long ptr, String code, String chunkName);

    private native boolean nativeSetLimits(long ptr, long timeoutMs, long memoryLimitBytes);

    private native long nativeMemUsed(long ptr);

    private native String nativeGetVersion(long ptr);
}
