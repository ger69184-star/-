package com.example.overlaypanel;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.IBinder;
import android.provider.Settings;
import android.text.Editable;
import android.text.TextWatcher;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.LayoutInflater;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;

import androidx.core.app.NotificationCompat;

import java.util.ArrayList;
import java.util.List;

/**
 * Foreground-service, который показывает плавающую панель
 * (TYPE_APPLICATION_OVERLAY) поверх других приложений.
 *
 * Возможности панели:
 *  - drag за заголовок (позиция сохраняется);
 *  - resize за ручку в правом нижнем углу (размер сохраняется);
 *  - сворачивание в плавающий кружок, разворачивание тапом по кружку;
 *  - настройки: тема (тёмная/светлая/синяя), прозрачность, размер шрифта;
 *  - сохранение всех настроек и позиции в SharedPreferences.
 */
public class OverlayService extends Service {

    private static final String TAG = "OverlayService";

    public static final String ACTION_STOP = "com.example.overlaypanel.ACTION_STOP";

    private static final String CHANNEL_ID = "overlay_panel_channel";
    private static final int NOTIFICATION_ID = 1001;

    /** True пока сервис жив (используется главной активити для статуса). */
    public static volatile boolean isRunning = false;

    private WindowManager windowManager;
    private OverlayPrefs prefs;

    private View panelView;
    private WindowManager.LayoutParams panelParams;

    private View bubbleView;
    private WindowManager.LayoutParams bubbleParams;

    // View развёрнутой панели (нужны для тем/шрифта при пересоздании).
    private View titleView;
    private View panelContainer;
    private View headerLayout;
    private View headerDivider;
    private View resizeHandle;
    private final List<View> secondaryTextViews = new ArrayList<>();

    /** Цвета одной темы оформления панели. */
    private static final class ThemeColors {
        final int panel;
        final int header;
        final int text;
        final int sub;
        final int primary;
        final int primaryText;
        final int secondary;
        final int secondaryText;
        final int editBg;
        final int stroke;

        ThemeColors(int panel, int header, int text, int sub, int primary, int primaryText,
                    int secondary, int secondaryText, int editBg, int stroke) {
            this.panel = panel;
            this.header = header;
            this.text = text;
            this.sub = sub;
            this.primary = primary;
            this.primaryText = primaryText;
            this.secondary = secondary;
            this.secondaryText = secondaryText;
            this.editBg = editBg;
            this.stroke = stroke;
        }
    }

    private static ThemeColors themeOf(int theme) {
        switch (theme) {
            case 1: // Светлая
                return new ThemeColors(
                        Color.parseColor("#FFFFFF"), Color.parseColor("#EEF2F7"),
                        Color.parseColor("#14212E"), Color.parseColor("#5A6B7C"),
                        Color.parseColor("#1976D2"), Color.WHITE,
                        Color.parseColor("#E3EAF2"), Color.parseColor("#14212E"),
                        Color.parseColor("#F7FAFC"), Color.parseColor("#C7D2DE"));
            case 2: // Синяя
                return new ThemeColors(
                        Color.parseColor("#0F2B46"), Color.parseColor("#0A1F33"),
                        Color.WHITE, Color.parseColor("#9FC7E8"),
                        Color.parseColor("#2196F3"), Color.WHITE,
                        Color.parseColor("#16405F"), Color.WHITE,
                        Color.parseColor("#0A1F33"), Color.parseColor("#2E6B96"));
            default: // Тёмная
                return new ThemeColors(
                        Color.parseColor("#1E2633"), Color.parseColor("#141B24"),
                        Color.WHITE, Color.parseColor("#A8B3C2"),
                        Color.parseColor("#2F80ED"), Color.WHITE,
                        Color.parseColor("#2A3544"), Color.WHITE,
                        Color.parseColor("#141B24"), Color.parseColor("#3A4756"));
        }
    }

    // ------------------------------------------------------------------ Жизненный цикл

    @Override
    public void onCreate() {
        super.onCreate();
        isRunning = true;
        prefs = new OverlayPrefs(this);
        windowManager = (WindowManager) getSystemService(WINDOW_SERVICE);
        createNotificationChannel();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            stopSelf();
            return START_NOT_STICKY;
        }

        startForegroundCompat();

        if (!Settings.canDrawOverlays(this)) {
            Log.w(TAG, "Нет разрешения SYSTEM_ALERT_WINDOW, останавливаюсь");
            Toast.makeText(this, "Нет разрешения показа поверх приложений", Toast.LENGTH_LONG).show();
            stopSelf();
            return START_NOT_STICKY;
        }

        if (panelView == null && bubbleView == null) {
            if (prefs.isExpanded()) {
                showPanel();
            } else {
                showBubble();
            }
        }
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        isRunning = false;
        saveCurrentPanelState();
        removeViewQuietly(panelView);
        removeViewQuietly(bubbleView);
        panelView = null;
        bubbleView = null;
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    // ------------------------------------------------------------------ Уведомление FGS

    private void createNotificationChannel() {
        NotificationManager manager = getSystemService(NotificationManager.class);
        if (manager == null) return;
        NotificationChannel channel = new NotificationChannel(
                CHANNEL_ID,
                getString(R.string.notification_channel_name),
                NotificationManager.IMPORTANCE_LOW);
        channel.setDescription(getString(R.string.notification_channel_desc));
        channel.setShowBadge(false);
        manager.createNotificationChannel(channel);
    }

    private Notification buildNotification() {
        Intent openApp = new Intent(this, MainActivity.class);
        openApp.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
        PendingIntent contentIntent = PendingIntent.getActivity(
                this, 0, openApp,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

        Intent stopIntent = new Intent(this, OverlayService.class).setAction(ACTION_STOP);
        PendingIntent stopPending = PendingIntent.getService(
                this, 1, stopIntent,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

        return new NotificationCompat.Builder(this, CHANNEL_ID)
                .setSmallIcon(R.drawable.ic_notification)
                .setContentTitle(getString(R.string.notification_title))
                .setContentText(getString(R.string.notification_text))
                .setPriority(NotificationCompat.PRIORITY_LOW)
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setContentIntent(contentIntent)
                .addAction(0, getString(R.string.notification_stop), stopPending)
                .build();
    }

    private void startForegroundCompat() {
        Notification notification = buildNotification();
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                // Android 14 (targetSdk 34) требует явно указывать тип FGS.
                startForeground(NOTIFICATION_ID, notification,
                        ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            } else {
                startForeground(NOTIFICATION_ID, notification);
            }
        } catch (Exception e) {
            Log.e(TAG, "startForeground failed, retry without type", e);
            try {
                startForeground(NOTIFICATION_ID, notification);
            } catch (Exception ignored) {
                Log.e(TAG, "startForeground failed twice", ignored);
            }
        }
    }

    // ------------------------------------------------------------------ Панель: показ

    private void showPanel() {
        if (panelView != null) return;

        LayoutInflater inflater = LayoutInflater.from(this);
        panelView = inflater.inflate(R.layout.overlay_panel, null, false);

        panelContainer = panelView.findViewById(R.id.panel_container);
        headerLayout = panelView.findViewById(R.id.header);
        headerDivider = panelView.findViewById(R.id.header_divider);
        titleView = panelView.findViewById(R.id.panel_title);
        resizeHandle = panelView.findViewById(R.id.resize_handle);

        TextView btnCollapse = panelView.findViewById(R.id.btn_collapse);
        TextView btnClose = panelView.findViewById(R.id.btn_close);
        EditText input1 = panelView.findViewById(R.id.input1);
        EditText input2 = panelView.findViewById(R.id.input2);
        Button btnAction1 = panelView.findViewById(R.id.btn_action1);
        Button btnAction2 = panelView.findViewById(R.id.btn_action2);
        TextView statusText = panelView.findViewById(R.id.status_text);
        RadioGroup themeGroup = panelView.findViewById(R.id.theme_group);
        RadioButton radioDark = panelView.findViewById(R.id.radio_dark);
        RadioButton radioLight = panelView.findViewById(R.id.radio_light);
        RadioButton radioBlue = panelView.findViewById(R.id.radio_blue);
        TextView labelTransparency = panelView.findViewById(R.id.label_transparency);
        TextView labelFont = panelView.findViewById(R.id.label_font);
        SeekBar seekTransparency = panelView.findViewById(R.id.seek_transparency);
        SeekBar seekFont = panelView.findViewById(R.id.seek_font);

        secondaryTextViews.clear();
        secondaryTextViews.add(panelView.findViewById(R.id.label_input1));
        secondaryTextViews.add(panelView.findViewById(R.id.label_input2));
        secondaryTextViews.add(panelView.findViewById(R.id.label_theme));
        secondaryTextViews.add(labelTransparency);
        secondaryTextViews.add(labelFont);
        secondaryTextViews.add(panelView.findViewById(R.id.hint_text));
        secondaryTextViews.add(statusText);

        // Восстановление текстов полей.
        input1.setText(prefs.getInput1());
        input2.setText(prefs.getInput2());
        input1.addTextChangedListener(savingWatcher(input1));
        input2.addTextChangedListener(savingWatcher(input2));

        // Кнопки действий.
        btnAction1.setOnClickListener(v -> {
            String msg = "Действие 1: поля «" + input1.getText() + "» / «" + input2.getText() + "»";
            statusText.setText(msg);
            Toast.makeText(this, msg, Toast.LENGTH_SHORT).show();
        });
        btnAction2.setOnClickListener(v -> {
            input1.setText("");
            input2.setText("");
            statusText.setText("Поля очищены");
            Toast.makeText(this, "Поля очищены", Toast.LENGTH_SHORT).show();
        });
        btnCollapse.setOnClickListener(v -> collapseToBubble());
        btnClose.setOnClickListener(v -> stopSelf());

        // Drag за заголовок и resize за угол.
        registerHeaderDrag(headerLayout);
        registerResizeHandle(resizeHandle);

        // Тема: начальное значение (до слушателя), затем слушатель.
        int theme = prefs.getTheme();
        if (theme == 1) {
            radioLight.setChecked(true);
        } else if (theme == 2) {
            radioBlue.setChecked(true);
        } else {
            radioDark.setChecked(true);
        }
        themeGroup.setOnCheckedChangeListener((group, checkedId) -> {
            int t = checkedId == R.id.radio_light ? 1
                    : checkedId == R.id.radio_blue ? 2 : 0;
            prefs.setTheme(t);
            applyTheme();
        });

        // Прозрачность.
        seekTransparency.setProgress(Math.round(prefs.getTransparency() * 100f));
        seekTransparency.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                float alpha = progress / 100f;
                prefs.setTransparency(alpha);
                if (panelView != null) panelView.setAlpha(alpha);
                labelTransparency.setText("Прозрачность: " + progress + "%");
            }

            @Override public void onStartTrackingTouch(SeekBar seekBar) { }
            @Override public void onStopTrackingTouch(SeekBar seekBar) { }
        });

        // Размер шрифта.
        seekFont.setProgress(Math.round(prefs.getFontSize()));
        seekFont.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                prefs.setFontSize(progress);
                applyFontSize(progress);
                labelFont.setText("Размер шрифта: " + progress + " sp");
            }

            @Override public void onStartTrackingTouch(SeekBar seekBar) { }
            @Override public void onStopTrackingTouch(SeekBar seekBar) { }
        });

        // Параметры окна поверх приложений.
        int screenW = getResources().getDisplayMetrics().widthPixels;
        int defaultWidth = Math.min(screenW - dp(16), dp(340));
        int width = prefs.getPanelWidth() > 0 ? prefs.getPanelWidth() : defaultWidth;
        int height = prefs.getPanelHeight() > 0
                ? prefs.getPanelHeight()
                : WindowManager.LayoutParams.WRAP_CONTENT;

        panelParams = new WindowManager.LayoutParams(
                width,
                height,
                WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
                WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
                PixelFormat.TRANSLUCENT);
        panelParams.gravity = Gravity.TOP | Gravity.LEFT;
        panelParams.softInputMode =
                WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE;
        panelParams.x = clamp(prefs.getPanelX(), 0, Math.max(0, screenW - dp(60)));
        panelParams.y = clamp(prefs.getPanelY(), 0,
                Math.max(0, getResources().getDisplayMetrics().heightPixels - dp(60)));

        applyTheme();
        applyFontSize(prefs.getFontSize());
        panelView.setAlpha(prefs.getTransparency());

        try {
            windowManager.addView(panelView, panelParams);
        } catch (Exception e) {
            Log.e(TAG, "addView(panel) failed", e);
            Toast.makeText(this, "Не удалось показать панель", Toast.LENGTH_LONG).show();
            panelView = null;
            stopSelf();
        }
    }

    // ------------------------------------------------------------------ Кружок: показ

    private void showBubble() {
        if (bubbleView != null) return;

        LayoutInflater inflater = LayoutInflater.from(this);
        bubbleView = inflater.inflate(R.layout.overlay_bubble, null, false);

        int bubbleSize = dp(60);
        int x = prefs.getBubbleX() >= 0 ? prefs.getBubbleX() : prefs.getPanelX();
        int y = prefs.getBubbleY() >= 0 ? prefs.getBubbleY() : prefs.getPanelY();

        bubbleParams = new WindowManager.LayoutParams(
                bubbleSize,
                bubbleSize,
                WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN,
                PixelFormat.TRANSLUCENT);
        bubbleParams.gravity = Gravity.TOP | Gravity.LEFT;
        bubbleParams.x = clamp(x, 0,
                Math.max(0, getResources().getDisplayMetrics().widthPixels - bubbleSize));
        bubbleParams.y = clamp(y, 0,
                Math.max(0, getResources().getDisplayMetrics().heightPixels - bubbleSize));

        registerBubbleDrag(bubbleView);

        try {
            windowManager.addView(bubbleView, bubbleParams);
        } catch (Exception e) {
            Log.e(TAG, "addView(bubble) failed", e);
            Toast.makeText(this, "Не удалось показать панель", Toast.LENGTH_LONG).show();
            bubbleView = null;
            stopSelf();
        }
    }

    private void collapseToBubble() {
        saveCurrentPanelState();
        removeViewQuietly(panelView);
        panelView = null;
        panelContainer = null;
        headerLayout = null;
        prefs.setExpanded(false);
        showBubble();
    }

    private void expandPanel() {
        if (bubbleView != null && bubbleParams != null) {
            prefs.saveBubblePosition(bubbleParams.x, bubbleParams.y);
        }
        removeViewQuietly(bubbleView);
        bubbleView = null;
        prefs.setExpanded(true);
        showPanel();
    }

    // ------------------------------------------------------------------ Drag / resize

    private void registerHeaderDrag(View header) {
        header.setOnTouchListener(new View.OnTouchListener() {
            private int startX;
            private int startY;
            private float touchX;
            private float touchY;

            @Override
            public boolean onTouch(View v, MotionEvent event) {
                if (panelParams == null || panelView == null) return false;
                switch (event.getAction()) {
                    case MotionEvent.ACTION_DOWN:
                        startX = panelParams.x;
                        startY = panelParams.y;
                        touchX = event.getRawX();
                        touchY = event.getRawY();
                        return true;
                    case MotionEvent.ACTION_MOVE: {
                        int newX = startX + Math.round(event.getRawX() - touchX);
                        int newY = startY + Math.round(event.getRawY() - touchY);
                        panelParams.x = clamp(newX, 0, maxXForPanel());
                        panelParams.y = clamp(newY, 0, maxYForPanel());
                        windowManager.updateViewLayout(panelView, panelParams);
                        return true;
                    }
                    case MotionEvent.ACTION_UP:
                    case MotionEvent.ACTION_CANCEL:
                        prefs.savePanelPosition(panelParams.x, panelParams.y);
                        return true;
                    default:
                        return false;
                }
            }
        });
    }

    private void registerResizeHandle(View handle) {
        handle.setOnTouchListener(new View.OnTouchListener() {
            private int startWidth;
            private int startHeight;
            private float touchX;
            private float touchY;

            @Override
            public boolean onTouch(View v, MotionEvent event) {
                if (panelParams == null || panelView == null) return false;
                switch (event.getAction()) {
                    case MotionEvent.ACTION_DOWN:
                        startWidth = panelParams.width > 0
                                ? panelParams.width : panelView.getWidth();
                        startHeight = panelParams.height > 0
                                ? panelParams.height : panelView.getHeight();
                        touchX = event.getRawX();
                        touchY = event.getRawY();
                        return true;
                    case MotionEvent.ACTION_MOVE: {
                        int screenW = getResources().getDisplayMetrics().widthPixels;
                        int screenH = getResources().getDisplayMetrics().heightPixels;
                        int newWidth = startWidth + Math.round(event.getRawX() - touchX);
                        int newHeight = startHeight + Math.round(event.getRawY() - touchY);
                        panelParams.width = clamp(newWidth, dp(260), Math.max(dp(260), screenW - dp(8)));
                        panelParams.height = clamp(newHeight, dp(320), Math.max(dp(320), screenH - dp(8)));
                        windowManager.updateViewLayout(panelView, panelParams);
                        return true;
                    }
                    case MotionEvent.ACTION_UP:
                    case MotionEvent.ACTION_CANCEL:
                        prefs.savePanelState(panelParams.x, panelParams.y,
                                panelParams.width, panelParams.height);
                        return true;
                    default:
                        return false;
                }
            }
        });
    }

    private void registerBubbleDrag(View bubble) {
        bubble.setOnTouchListener(new View.OnTouchListener() {
            private int startX;
            private int startY;
            private float touchX;
            private float touchY;
            private boolean dragging;

            @Override
            public boolean onTouch(View v, MotionEvent event) {
                if (bubbleParams == null) return false;
                switch (event.getAction()) {
                    case MotionEvent.ACTION_DOWN:
                        startX = bubbleParams.x;
                        startY = bubbleParams.y;
                        touchX = event.getRawX();
                        touchY = event.getRawY();
                        dragging = false;
                        return true;
                    case MotionEvent.ACTION_MOVE: {
                        float dx = event.getRawX() - touchX;
                        float dy = event.getRawY() - touchY;
                        if (!dragging && Math.hypot(dx, dy) > dp(10)) {
                            dragging = true;
                        }
                        if (dragging) {
                            // Клампим по размеру КРУЖКА (60dp), а не панели:
                            // иначе кружок уезжал на 60dp за правый/нижний край экрана.
                            int size = dp(60);
                            int maxX = Math.max(0,
                                    getResources().getDisplayMetrics().widthPixels - size);
                            int maxY = Math.max(0,
                                    getResources().getDisplayMetrics().heightPixels - size);
                            bubbleParams.x = clamp(startX + Math.round(dx), 0, maxX);
                            bubbleParams.y = clamp(startY + Math.round(dy), 0, maxY);
                            windowManager.updateViewLayout(bubble, bubbleParams);
                        }
                        return true;
                    }
                    case MotionEvent.ACTION_UP:
                        if (dragging) {
                            prefs.saveBubblePosition(bubbleParams.x, bubbleParams.y);
                        } else {
                            expandPanel();
                        }
                        return true;
                    case MotionEvent.ACTION_CANCEL:
                        return true;
                    default:
                        return false;
                }
            }
        });
    }

    // ------------------------------------------------------------------ Тема / шрифт

    private void applyTheme() {
        if (panelView == null) return;
        ThemeColors theme = themeOf(prefs.getTheme());
        applyThemeToTree(panelView, theme);
    }

    private void applyThemeToTree(View view, ThemeColors theme) {
        if (view == panelContainer) {
            view.setBackground(rounded(theme.panel, theme.stroke, 1, 16));
        } else if (view == headerLayout) {
            view.setBackground(headerBackground(theme));
        } else if (view == headerDivider) {
            view.setBackgroundColor(theme.stroke);
        } else if (view instanceof EditText) {
            EditText edit = (EditText) view;
            edit.setBackground(rounded(theme.editBg, theme.stroke, 1, 10));
            edit.setTextColor(theme.text);
            edit.setHintTextColor(theme.sub);
        } else if (view.getId() == R.id.btn_action1 && view instanceof Button) {
            Button b = (Button) view;
            b.setBackground(rounded(theme.primary, Color.TRANSPARENT, 0, 10));
            b.setTextColor(theme.primaryText);
        } else if (view.getId() == R.id.btn_action2 && view instanceof Button) {
            Button b = (Button) view;
            b.setBackground(rounded(theme.secondary, Color.TRANSPARENT, 0, 10));
            b.setTextColor(theme.secondaryText);
        } else if (view.getId() == R.id.btn_collapse || view.getId() == R.id.btn_close) {
            view.setBackground(rounded(theme.secondary, Color.TRANSPARENT, 0, 8));
            if (view instanceof TextView) {
                ((TextView) view).setTextColor(theme.secondaryText);
            }
        } else if (view instanceof RadioButton) {
            ((RadioButton) view).setTextColor(theme.text);
        } else if (view instanceof SeekBar) {
            SeekBar seek = (SeekBar) view;
            applySeekTint(seek, theme.primary);
        } else if (view instanceof TextView) {
            TextView tv = (TextView) view;
            tv.setTextColor(secondaryTextViews.contains(view) ? theme.sub : theme.text);
        }

        if (view instanceof ViewGroup) {
            ViewGroup group = (ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); i++) {
                applyThemeToTree(group.getChildAt(i), theme);
            }
        }
    }

    private void applySeekTint(SeekBar seek, int color) {
        try {
            Drawable progress = seek.getProgressDrawable();
            if (progress != null) progress.setTint(color);
            Drawable thumb = seek.getThumb();
            if (thumb != null) thumb.setTint(color);
        } catch (Exception e) {
            Log.d(TAG, "seek tint failed", e);
        }
    }

    private void applyFontSize(float sp) {
        if (panelView == null) return;
        applyFontSizeToTree(panelView, sp);
    }

    private void applyFontSizeToTree(View view, float sp) {
        if (view == resizeHandle) {
            // Ручка ресайза всегда одного размера, чтобы её было легко захватить.
        } else if (view instanceof TextView) {
            float size = view == titleView ? sp + 2f : sp;
            ((TextView) view).setTextSize(TypedValue.COMPLEX_UNIT_SP, size);
        }
        // Применяем размер ко всем TextView внутри (заголовок, кнопки, поля).
        if (view instanceof ViewGroup) {
            ViewGroup group = (ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); i++) {
                applyFontSizeToTree(group.getChildAt(i), sp);
            }
        }
    }

    // ------------------------------------------------------------------ Утилиты

    private TextWatcher savingWatcher(EditText field) {
        return new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int start, int count, int after) { }
            @Override public void onTextChanged(CharSequence s, int start, int before, int count) { }
            @Override
            public void afterTextChanged(Editable s) {
                if (field.getId() == R.id.input1) {
                    prefs.setInput1(s.toString());
                } else {
                    prefs.setInput2(s.toString());
                }
            }
        };
    }

    private GradientDrawable rounded(int color, int strokeColor, int strokeDp, int radiusDp) {
        GradientDrawable drawable = new GradientDrawable();
        drawable.setShape(GradientDrawable.RECTANGLE);
        drawable.setColor(color);
        drawable.setCornerRadius(dp(radiusDp));
        if (strokeDp > 0) {
            drawable.setStroke(dp(strokeDp), strokeColor);
        }
        return drawable;
    }

    private GradientDrawable headerBackground(ThemeColors theme) {
        GradientDrawable drawable = new GradientDrawable();
        drawable.setShape(GradientDrawable.RECTANGLE);
        drawable.setColor(theme.header);
        float r = dp(16);
        // Порядок углов: top-left, top-right, bottom-right, bottom-left.
        drawable.setCornerRadii(new float[]{r, r, r, r, 0, 0, 0, 0});
        return drawable;
    }

    private void saveCurrentPanelState() {
        if (panelView != null && panelParams != null && prefs != null) {
            prefs.savePanelState(panelParams.x, panelParams.y,
                    panelParams.width, panelParams.height);
        }
    }

    private void removeViewQuietly(View view) {
        if (view == null || windowManager == null) return;
        try {
            windowManager.removeView(view);
        } catch (Exception e) {
            Log.d(TAG, "removeView failed", e);
        }
    }

    private int maxXForPanel() {
        int screenW = getResources().getDisplayMetrics().widthPixels;
        return Math.max(0, screenW - dp(60));
    }

    private int maxYForPanel() {
        int screenH = getResources().getDisplayMetrics().heightPixels;
        return Math.max(0, screenH - dp(60));
    }

    private int dp(float value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private static int clamp(int value, int min, int max) {
        return Math.max(min, Math.min(max, value));
    }
}
