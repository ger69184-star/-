package com.example.overlaypanel;

import android.Manifest;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.widget.TextView;
import android.util.Log;
import android.widget.Button;
import android.widget.Toast;

import androidx.appcompat.app.AppCompatActivity;
import androidx.core.content.ContextCompat;

import com.example.overlaypanel.lua.LuaRuntime;
import com.example.overlaypanel.lua.LuaScriptManager;

import java.io.File;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Главная активити: проверка разрешения SYSTEM_ALERT_WINDOW,
 * запуск/остановка foreground-service с плавающей панелью.
 */
public class MainActivity extends AppCompatActivity {

    private static final int REQUEST_POST_NOTIFICATIONS = 1001;

    private TextView statusText;
    private Button btnGrant;
    private Button btnStart;
    private Button btnStop;
    private Button btnLuaDemo;
    private Button btnMemhookDemo;

    /** Lua-скрипты не блокируют UI-поток: рантайм крутится в отдельном потоке. */
    private final ExecutorService luaExecutor = Executors.newSingleThreadExecutor();

    /** Запуск панели отложен до ответа по разрешению на уведомления. */
    private boolean pendingStart;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        statusText = findViewById(R.id.status_text);
        btnGrant = findViewById(R.id.btn_grant_permission);
        btnStart = findViewById(R.id.btn_start);
        btnStop = findViewById(R.id.btn_stop);
        btnLuaDemo = findViewById(R.id.btn_lua_demo);
        btnMemhookDemo = findViewById(R.id.btn_memhook_demo);

        btnGrant.setOnClickListener(v -> openOverlayPermissionSettings());
        btnStart.setOnClickListener(v -> startPanel());
        btnStop.setOnClickListener(v -> {
            pendingStart = false;
            stopService(new Intent(this, OverlayService.class));
            Toast.makeText(this, "Панель остановлена", Toast.LENGTH_SHORT).show();
            refreshStatus();
        });
        btnLuaDemo.setOnClickListener(v -> runLuaDemo());
        btnMemhookDemo.setOnClickListener(v -> runMemhookDemo());
    }

    @Override
    protected void onDestroy() {
        luaExecutor.shutdownNow();
        super.onDestroy();
    }

    /**
     * Демо Lua-модуля: копирует assets/scripts/*.lua в filesDir/scripts/
     * и выполняет example.lua (чтение 4 байт по адресу из /proc/self/maps,
     * вывод hex, запись обратно) в фоновом потоке. Вывод скрипта — в logcat,
     * результат — в статус и Toast. См. lua-runtime/README.md.
     */
    private void runLuaDemo() {
        btnLuaDemo.setEnabled(false);
        statusText.setText("Lua: выполняю example.lua… (вывод — в logcat, тег LuaRuntime)");
        luaExecutor.execute(() -> {
            LuaRuntime.RunResult result;
            try {
                result = LuaScriptManager.runScript(this, "example.lua",
                        line -> Log.i("LuaRuntime", line));
            } catch (Exception e) {
                result = LuaRuntime.RunResult.failure("unexpected: " + e);
            }
            final LuaRuntime.RunResult r = result;
            runOnUiThreadSafe(() -> {
                btnLuaDemo.setEnabled(true);
                if (r.success) {
                    statusText.setText("Lua: example.lua выполнен успешно (см. logcat)");
                    Toast.makeText(this, "Lua example.lua: OK", Toast.LENGTH_SHORT).show();
                } else {
                    statusText.setText("Lua: ошибка скрипта:\n" + r.error);
                    Toast.makeText(this, "Lua: ошибка скрипта", Toast.LENGTH_LONG).show();
                }
            });
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshStatus();
    }

    /**
     * Демо модуля memhook из Kotlin (MemHookDemo.kt): поиск сигнатуры в либе,
     * inline-хук своей заглушки, проверка версии replacement, оригинал через
     * trampoline и восстановление. Работает в фоновом потоке, вывод — в logcat.
     */
    private void runMemhookDemo() {
        btnMemhookDemo.setEnabled(false);
        statusText.setText("MemHook: выполняю тестовый сценарий… (вывод — в logcat, тег MemHook)");
        luaExecutor.execute(() -> {
            String report;
            try {
                report = MemHookDemo.INSTANCE.run();
            } catch (Throwable t) {
                report = "MemHook demo crashed: " + t;
                Log.e("MemHookDemo", report, t);
            }
            final String r = report;
            runOnUiThreadSafe(() -> {
                btnMemhookDemo.setEnabled(true);
                boolean passed = r.contains("MEMHOOK DEMO: PASS");
                statusText.setText(passed
                        ? "MemHook: тестовый сценарий пройден (PASS, см. logcat)"
                        : "MemHook: сценарий не пройден:\n" + r);
                Toast.makeText(this, passed ? "MemHook demo: PASS" : "MemHook demo: FAIL",
                        Toast.LENGTH_LONG).show();
            });
        });
    }

    private void refreshStatus() {
        boolean overlayGranted = Settings.canDrawOverlays(this);
        boolean running = OverlayService.isRunning;

        StringBuilder sb = new StringBuilder();
        sb.append("Разрешение поверх приложений: ")
                .append(overlayGranted ? "выдано" : "НЕ выдано").append('\n');
        sb.append("Foreground-service: ")
                .append(running ? "работает, панель показана" : "остановлен");
        statusText.setText(sb.toString());

        btnGrant.setEnabled(!overlayGranted);
        btnStart.setEnabled(overlayGranted && !running);
        btnStop.setEnabled(running);
    }

    private void openOverlayPermissionSettings() {
        Intent intent = new Intent(
                Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
                Uri.parse("package:" + getPackageName()));
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            startActivity(intent);
        } catch (Exception e) {
            // Запасной вариант для прошивок без этого экрана.
            startActivity(new Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION));
        }
    }

    private void startPanel() {
        if (!Settings.canDrawOverlays(this)) {
            Toast.makeText(this,
                    "Сначала разрешите показ поверх приложений (шаг 1)",
                    Toast.LENGTH_LONG).show();
            openOverlayPermissionSettings();
            return;
        }
        // Android 13+: сервису нужно уведомление, запрашиваем разрешение.
        if (Build.VERSION.SDK_INT >= 33
                && ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) {
            pendingStart = true;
            requestPermissions(
                    new String[]{Manifest.permission.POST_NOTIFICATIONS},
                    REQUEST_POST_NOTIFICATIONS);
            return;
        }
        actuallyStartService();
    }

    /**
     * runOnUiThread с проверкой жизненного цикла: фоновый поток мог завершить
     * работу уже после onDestroy — трогать View тогда нельзя.
     */
    private void runOnUiThreadSafe(Runnable action) {
        if (isFinishing() || isDestroyed()) return;
        runOnUiThread(() -> {
            if (isFinishing() || isDestroyed()) return;
            action.run();
        });
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQUEST_POST_NOTIFICATIONS && pendingStart) {
            pendingStart = false;
            // Даже с запретом уведомлений сервис запустится: система просто
            // скроет уведомление из шторки, но foreground-service продолжит работу.
            boolean granted = grantResults.length > 0
                    && grantResults[0] == PackageManager.PERMISSION_GRANTED;
            if (!granted) {
                Toast.makeText(this,
                        "Уведомление будет скрыто, но панель всё равно запустится",
                        Toast.LENGTH_LONG).show();
            }
            actuallyStartService();
        }
    }

    private void actuallyStartService() {
        Intent intent = new Intent(this, OverlayService.class);
        // Обязательный вызов для foreground-service (API 26+).
        ContextCompat.startForegroundService(this, intent);
        refreshStatus();
    }
}
