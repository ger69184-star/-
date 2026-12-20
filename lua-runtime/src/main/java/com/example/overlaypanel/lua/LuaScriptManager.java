package com.example.overlaypanel.lua;

import android.content.Context;
import android.content.res.AssetManager;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;

/**
 * Скрипты: {@code .lua}-файлы лежат в папке приложения
 * ({@code filesDir/scripts/}). При первом запуске (или когда скрипт в assets
 * обновился) они копируются туда из {@code assets/scripts/}, после чего
 * исполняются обычным {@link LuaRuntime#runFile(File)} уже с диска —
 * с файлового пути, а не из ресурсов. Так скрипты можно править/подкидывать
 * в папку приложения без пересборки APK.
 */
public final class LuaScriptManager {

    private static final String ASSETS_DIR = "scripts";
    private static final String SCRIPTS_DIR_NAME = "scripts";

    private LuaScriptManager() {
    }

    /** Папка скриптов приложения ({@code <filesDir>/scripts}), создаётся при необходимости. */
    public static File scriptsDir(Context context) {
        File dir = new File(context.getFilesDir(), SCRIPTS_DIR_NAME);
        if (!dir.exists()) {
            //noinspection ResultOfMethodCallIgnored
            dir.mkdirs();
        }
        return dir;
    }

    /**
     * Скопировать {@code assets/scripts/*.lua} в папку приложения.
     * Файл перезаписывается, только если в assets он другого размера
     * (быстрая проверка свежести без записи на каждый старт).
     *
     * @return сколько файлов реально скопировано
     */
    public static int copyAssetScripts(Context context) throws IOException {
        AssetManager assets = context.getAssets();
        String[] names = assets.list(ASSETS_DIR);
        if (names == null) return 0;
        Arrays.sort(names);

        File dir = scriptsDir(context);
        int copied = 0;
        for (String name : names) {
            if (!name.endsWith(".lua")) continue;
            File dest = new File(dir, name);
            if (dest.isFile() && dest.length() > 0) {
                try (InputStream probe = assets.open(ASSETS_DIR + "/" + name)) {
                    if (probe.available() == dest.length()) continue;  // уже актуальная копия
                }
            }
            copyAtomically(assets.open(ASSETS_DIR + "/" + name), dest);
            copied++;
        }
        return copied;
    }

    private static void copyAtomically(InputStream in, File dest) throws IOException {
        File tmp = new File(dest.getParentFile(), dest.getName() + ".tmp");
        try (InputStream src = in; FileOutputStream out = new FileOutputStream(tmp)) {
            byte[] buffer = new byte[8192];
            int n;
            while ((n = src.read(buffer)) != -1) {
                out.write(buffer, 0, n);
            }
        }
        if (!tmp.renameTo(dest)) {
            // renameTo может отказать из-за существующего файла на экзотических ФС.
            //noinspection ResultOfMethodCallIgnored
            dest.delete();
            if (!tmp.renameTo(dest)) {
                throw new IOException("cannot install script: " + dest.getAbsolutePath());
            }
        }
    }

    /** Все .lua скрипты в папке приложения, по имени. */
    public static List<File> listScripts(Context context) {
        File[] files = scriptsDir(context).listFiles((dir, name) -> name.endsWith(".lua"));
        List<File> result = new ArrayList<>();
        if (files != null) {
            Arrays.sort(files, Comparator.comparing(File::getName));
            result.addAll(Arrays.asList(files));
        }
        return result;
    }

    /**
     * Удобный запуск скрипта по имени из папки приложения: копирует ассеты,
     * создаёт рантайм с лимитами по умолчанию, выполняет и закрывает рантайм.
     */
    public static LuaRuntime.RunResult runScript(Context context, String fileName,
                                                 LuaRuntime.LogListener logListener) {
        try {
            copyAssetScripts(context);
        } catch (IOException e) {
            return LuaRuntime.RunResult.failure("copy scripts failed: " + e.getMessage());
        }
        File script = new File(scriptsDir(context), fileName);
        if (!script.isFile()) {
            return LuaRuntime.RunResult.failure("script not found: " + script.getAbsolutePath());
        }
        try (LuaRuntime runtime = new LuaRuntime(logListener,
                LuaRuntime.DEFAULT_TIMEOUT_MS, LuaRuntime.DEFAULT_MEMORY_LIMIT_BYTES)) {
            return runtime.runFile(script);
        }
    }
}
