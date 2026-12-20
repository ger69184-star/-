# JNI-методы ищутся по именам — не переименовывать и не вырезать.
-keepnames class com.example.overlaypanel.memhook.MemHook {
    native <methods>;
}
-keep class com.example.overlaypanel.memhook.MemHook { *; }
