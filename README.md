# Overlay Panel — плавающая оверлей-панель (Android)

Android-приложение: плавающая панель поверх других приложений
(`SYSTEM_ALERT_WINDOW`, `TYPE_APPLICATION_OVERLAY`), удерживаемая
foreground-service с постоянным уведомлением.

- **minSdk 29 (Android 10)**, **targetSdk / compileSdk 34**
- Язык: Java 17, без Kotlin; зависимости: AndroidX AppCompat, Material, Core

## Что умеет панель

- Заголовок, два текстовых поля, две кнопки действий и строка статуса
- **Drag за заголовок** — панель перетаскивается пальцем
- **Resize за угол ◢** в правом нижнем углу (мин. 260×320 dp)
- **Сворачивание кнопкой «—» в плавающий кружок**: кружок можно
  перетаскивать, тап по нему разворачивает панель обратно
- Кнопка «✕» закрывает панель и останавливает сервис
- **Настройки в самой панели**: тема (тёмная / светлая / синяя),
  прозрачность (30–100%), размер шрифта (12–24 sp) — применяются мгновенно
- **Всё сохраняется** в SharedPreferences: позиция и размер панели,
  позиция кружка, тема, прозрачность, шрифт и тексты полей
- Foreground-service с уведомлением (Android 14+: тип
  `specialUse` + `FOREGROUND_SERVICE_SPECIAL_USE`)

## Структура проекта

```
app/src/main/
├── AndroidManifest.xml                  Разрешения, активити, сервис (specialUse)
├── java/com/example/overlaypanel/
│   ├── MainActivity.java                Разрешение overlay, старт/стоп сервиса
│   ├── OverlayService.java              FGS, окно панели/кружка, drag/resize, темы
│   └── OverlayPrefs.java                SharedPreferences: позиция + настройки
└── res/
    ├── layout/
    │   ├── activity_main.xml            Главный экран
    │   ├── overlay_panel.xml            Плавающая панель
    │   └── overlay_bubble.xml           Свёрнутое состояние (кружок)
    ├── drawable/                        Фоны панели/полей/кнопок/кружка, иконки
    ├── mipmap-anydpi-v26/               Adaptive-иконка приложения
    └── values/                          strings, colors, Material3-тема
build.gradle.kts / settings.gradle.kts / gradle.properties
gradle/wrapper/gradle-wrapper.properties  (Gradle 8.4 + AGP 8.3.2)
```

> Файл `FunPay.Tools.Android.1.4.6.zip` в корне репозитория к этому
> проекту не относится — он остался от исходного коммита.

## Сборка

Нужно: JDK 17 и Android SDK (platform 34, build-tools 34).
В песочнице, где писался проект, JDK/Android SDK недоступны, поэтому
APK здесь не собирался — проект собирается стандартным способом:

### Android Studio
1. Открыть корень проекта (`/` этого репозитория) как проект.
2. Дождаться синхронизации Gradle (Android Studio сгенерирует
   `gradlew`/`gradle-wrapper.jar`, если их нет).
3. **Build → Build APK(s)** или ▶ Run на устройстве/эмуляторе API 29+.

### Командная строка
```bash
# если wrapper отсутствует в проекте (есть только gradle-wrapper.properties):
gradle wrapper --gradle-version 8.4 --distribution-type bin

./gradlew assembleDebug
# APK: app/build/outputs/apk/debug/app-debug.apk
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

## Использование

1. Запустить приложение → кнопка **«1. Разрешить показ поверх приложений»**
   (откроется системный экран `SYSTEM_ALERT_WINDOW`), вернуться назад.
2. Кнопка **«2. Запустить панель»** — на Android 13+ также запросится
   разрешение на уведомления для FGS.
3. Панель висит поверх всех приложений и сворачивается в кружок кнопкой «—».


---

## Lua-модуль (`lua-runtime/`)

Встраиваемый Lua 5.4.6 через NDK: `:lua-runtime` — Android library модуль
(`liboverlaylua.so`), подключён в `:app`.

- JNI-мост (`lua_bridge.cpp`): песочница (без io/os/package/debug/require/load,
  лимиты времени и памяти, вывод print в logcat/LogListener), ошибки скрипта
  возвращаются строкой с traceback и не роняют приложение
- Lua API `host`/`mem`: чтение/запись памяти процесса по адресу, `patch`/`patch_hex`,
  `host.call`/`call_i` (arm64/x86_64), доступ к `/proc/self/maps`
  (`host.maps`, `maps_text`, `find_module`, `module_base`)
- Скрипты грузятся из папки приложения `filesDir/scripts/`
  (копируются из `assets/scripts/` через `LuaScriptManager`);
  пример `app/src/main/assets/scripts/example.lua`: прочитать 4 байта по адресу
  из maps, вывести hex, записать обратно — запуск кнопкой «Lua: выполнить
  example.lua» на главном экране
- Полное описание API, песочницы и файлов модуля: [`lua-runtime/README.md`](lua-runtime/README.md)


---

## MemHook-модуль (`memhook/`)

Native-агент патчинга памяти своего процесса (C++/NDK, `:memhook`):

- `read_mem`/`write_mem`: запись через `mprotect` нужных страниц с восстановлением
  прав и сбросом кэша инструкций (`__builtin___clear_cache`)
- `find_pattern` (сигнатуры вида `"48 8B ?? C3"`): поиск в памяти модуля и во всех
  читаемых областях из `/proc/self/maps`
- Inline-хуки (`install_hook`/`remove_hook`, arm64-v8a/x86_64): пролог сохраняется
  в trampoline, оригинал доступен через него же, снятие хука восстанавливает байты
- Логирование всех операций в logcat (тег `MemHook`); ошибки — `lastError()`, не краш
- Тестовый сценарий из Kotlin (`MemHookDemo.kt`, кнопка «MemHook: тест inline-хука»):
  перехват своей заглушки `x+41` → `x+1000`, оригинал через trampoline, восстановление

Полное описание API и ограничений: [`memhook/README.md`](memhook/README.md)

