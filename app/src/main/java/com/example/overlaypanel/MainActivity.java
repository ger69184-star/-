package com.example.overlaypanel;

import android.Manifest;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.widget.Button;
import android.widget.TextView;
import android.widget.Toast;

import androidx.appcompat.app.AppCompatActivity;
import androidx.core.content.ContextCompat;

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

        btnGrant.setOnClickListener(v -> openOverlayPermissionSettings());
        btnStart.setOnClickListener(v -> startPanel());
        btnStop.setOnClickListener(v -> {
            pendingStart = false;
            stopService(new Intent(this, OverlayService.class));
            Toast.makeText(this, "Панель остановлена", Toast.LENGTH_SHORT).show();
            refreshStatus();
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshStatus();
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
