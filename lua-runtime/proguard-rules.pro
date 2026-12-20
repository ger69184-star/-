# LuaRuntime вызывает onLuaLog из JNI и грузит натив по имени —
# такие методы нельзя переименовывать/вырезать минификатором.
-keepnames class com.example.overlaypanel.lua.LuaRuntime {
    native <methods>;
    public void onLuaLog(java.lang.String);
}
-keep class com.example.overlaypanel.lua.** { *; }
