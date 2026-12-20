package com.example.overlaypanel;

import android.content.Context;
import android.content.SharedPreferences;

/**
 * Сохранение позиции панели/кружка и настроек (тема, прозрачность, шрифт,
 * тексты полей) в SharedPreferences.
 *
 * Значения ширины/высоты &lt;= 0 означают «по умолчанию»
 * (ширина — под экран, высота — WRAP_CONTENT): тогда сервис сам
 * подставляет разумные значения под конкретное устройство.
 */
public final class OverlayPrefs {

    private static final String FILE_NAME = "overlay_panel_prefs";

    private static final String KEY_X = "panel_x";
    private static final String KEY_Y = "panel_y";
    private static final String KEY_WIDTH = "panel_width";
    private static final String KEY_HEIGHT = "panel_height";
    private static final String KEY_BUBBLE_X = "bubble_x";
    private static final String KEY_BUBBLE_Y = "bubble_y";
    private static final String KEY_TRANSPARENCY = "transparency";
    private static final String KEY_FONT_SIZE = "font_size";
    private static final String KEY_THEME = "theme";
    private static final String KEY_EXPANDED = "expanded";
    private static final String KEY_INPUT1 = "input1";
    private static final String KEY_INPUT2 = "input2";

    public static final float DEFAULT_TRANSPARENCY = 0.92f;
    public static final float DEFAULT_FONT_SIZE = 15f;
    public static final int DEFAULT_THEME = 0;

    private final SharedPreferences prefs;

    public OverlayPrefs(Context context) {
        prefs = context.getSharedPreferences(FILE_NAME, Context.MODE_PRIVATE);
    }

    // --- Позиция и размер панели ---

    public int getPanelX() {
        return prefs.getInt(KEY_X, 0);
    }

    public int getPanelY() {
        return prefs.getInt(KEY_Y, 0);
    }

    /** Ширина панели в px, либо &lt;= 0 — значение по умолчанию. */
    public int getPanelWidth() {
        return prefs.getInt(KEY_WIDTH, 0);
    }

    /** Высота панели в px, либо &lt;= 0 — WRAP_CONTENT. */
    public int getPanelHeight() {
        return prefs.getInt(KEY_HEIGHT, 0);
    }

    public void savePanelPosition(int x, int y) {
        prefs.edit().putInt(KEY_X, x).putInt(KEY_Y, y).apply();
    }

    /** Сохранить позицию и размер (size &lt;= 0 не перезаписывает ширину/высоту). */
    public void savePanelState(int x, int y, int width, int height) {
        SharedPreferences.Editor e = prefs.edit()
                .putInt(KEY_X, x)
                .putInt(KEY_Y, y);
        if (width > 0) e.putInt(KEY_WIDTH, width);
        if (height > 0) e.putInt(KEY_HEIGHT, height);
        e.apply();
    }

    // --- Позиция плавающего кружка ---

    /** -1 — кружок ещё не двигали, взять позицию панели. */
    public int getBubbleX() {
        return prefs.getInt(KEY_BUBBLE_X, -1);
    }

    public int getBubbleY() {
        return prefs.getInt(KEY_BUBBLE_Y, -1);
    }

    public void saveBubblePosition(int x, int y) {
        prefs.edit().putInt(KEY_BUBBLE_X, x).putInt(KEY_BUBBLE_Y, y).apply();
    }

    // --- Настройки ---

    public float getTransparency() {
        return prefs.getFloat(KEY_TRANSPARENCY, DEFAULT_TRANSPARENCY);
    }

    public void setTransparency(float value) {
        prefs.edit().putFloat(KEY_TRANSPARENCY, value).apply();
    }

    public float getFontSize() {
        return prefs.getFloat(KEY_FONT_SIZE, DEFAULT_FONT_SIZE);
    }

    public void setFontSize(float sp) {
        prefs.edit().putFloat(KEY_FONT_SIZE, sp).apply();
    }

    /** 0 — тёмная, 1 — светлая, 2 — синяя. */
    public int getTheme() {
        return prefs.getInt(KEY_THEME, DEFAULT_THEME);
    }

    public void setTheme(int theme) {
        prefs.edit().putInt(KEY_THEME, theme).apply();
    }

    /** true — панель развёрнута, false — свёрнута в кружок. */
    public boolean isExpanded() {
        return prefs.getBoolean(KEY_EXPANDED, true);
    }

    public void setExpanded(boolean expanded) {
        prefs.edit().putBoolean(KEY_EXPANDED, expanded).apply();
    }

    // --- Тексты полей ---

    public String getInput1() {
        String v = prefs.getString(KEY_INPUT1, "");
        return v != null ? v : "";
    }

    public void setInput1(String text) {
        prefs.edit().putString(KEY_INPUT1, text).apply();
    }

    public String getInput2() {
        String v = prefs.getString(KEY_INPUT2, "");
        return v != null ? v : "";
    }

    public void setInput2(String text) {
        prefs.edit().putString(KEY_INPUT2, text).apply();
    }
}
