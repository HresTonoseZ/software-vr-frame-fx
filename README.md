# FrameFX

Постобработка **всей итоговой картинки** в шлеме Steam Frame: резкость, уровни,
цвет, LUT, дебандинг. Обрабатывается всё, что видно в шлеме: игры, Steam UI,
панели, passthrough. Настройки — в панели в дашборде SteamVR.

> Статус: первая версия, **на реальном шлеме ещё не проверялась**. Начните с
> проверки (этап 0 ниже) и держите под рукой аварийный выключатель.

## Как это устроено

```
игра / Steam UI ─► vrcompositor ── рендерит в «теневые» изображения FrameFX
                                    │ vkQueuePresentKHR (перехват)
                                    ▼
              VkLayer_framefx: один проход (fragment shader) ─► дисплей шлема
                                    ▲
         $XDG_RUNTIME_DIR/framefx/state (shared memory) ◄── framefx-overlay
```

| Часть | Что делает |
|---|---|
| `layer/` — **VkLayer_framefx** | Неявный Vulkan-слой. Активен только в процессе `vrcompositor`, в остальных процессах ничего не делает. Отдаёт компоновщику теневые изображения вместо изображений swapchain и при present одним проходом пишет обработанный кадр в настоящий swapchain. |
| `shaders/framefx.frag` | Дебандинг → CAS-резкость (только по яркости, с маской «центр линзы») → 3D LUT → дизеринг. |
| `common/` | Протокол shared memory, пресеты, цветовой конвейер. **Весь цвет запекается на CPU в 3D LUT 33³**, поэтому на GPU это одна выборка на пиксель, сколько бы ползунков ни было. |
| `overlay/` — **framefx-overlay** | OpenVR dashboard-оверлей (ImGui + EGL/GLES). `libopenvr_api.so` подгружается из установленного SteamVR, бинарники Valve в пакет не входят. |
| `presets/` | 7 готовых пресетов и `schema.json`. |
| `shaders/examples/` | Примеры своих шейдеров: виньетка, плёночное зерно, локальный контраст, помощь при дальтонизме. |

## Свои шейдеры

Свой эффект — это файл `.glsl` с одной функцией
`vec3 fx_effect(vec3 color, FxContext ctx)` и аннотациями `// @param`, по
которым в панели появляются ползунки. Положите файл в
`~/.local/share/framefx/user/shaders/`: панель скомпилирует его (glslang) и подхватит
изменения сразу после сохранения. Все включённые шейдеры выполняются в том же
единственном проходе, что и встроенные эффекты.

```glsl
// @name Виньетка
// @param float strength "Сила" 0 1 0.4
vec3 fx_effect(vec3 color, FxContext ctx) {
  float r = length((ctx.eye_uv - 0.5) * 2.0);
  return color * mix(1.0, 1.0 - smoothstep(0.4, 1.3, r), strength);
}
```

Проверка без шлема: `framefx-overlay --check-shader my.glsl`.
Подробности: [docs/custom-shaders.md](docs/custom-shaders.md).

Обработка идёт после дисторсии линз. Цвет и уровни от этого не зависят.
Резкость считается по яркости, чтобы не сломать коррекцию хроматических аберраций.

## Сборка

Нужен aarch64 Linux. Выберите любой вариант.

**GitHub Actions (проще всего).** Запушьте репозиторий. Workflow `build`
соберёт пакет на arm64-раннере и выложит артефакт `framefx-aarch64`.
Для публичных репозиториев arm64-раннеры бесплатны. Для приватного задайте
переменную `FRAMEFX_ARM_RUNNER` или соберите через Docker.

**Docker на ПК** (через эмуляцию QEMU, медленно):

```powershell
.\packaging\build.ps1
```

Результат: `dist\framefx-aarch64.tar.gz`.

**На aarch64-машине:** `bash packaging/package.sh`. Нужны cmake, ninja,
python3, glslangValidator, заголовки EGL и GLES (библиотеку glslang для
своих шейдеров CMake скачает сам).

## Установка на шлем

1. На шлеме: Settings → System → **Developer Mode**. Задайте пароль и включите SSH.
2. **Этап 0 — проверка, ничего не меняет:**
   ```powershell
   .\packaging\deploy.ps1 -Probe
   ```
   Покажет, работает ли `vrcompositor` через Vulkan, запущен ли он в контейнере,
   какие неявные слои видит и где лежит `libopenvr_api.so`.
3. Установка:
   ```powershell
   .\packaging\deploy.ps1 -FrameHost frame.local
   ```
   Можно и вручную: распакуйте архив на шлеме и выполните `bash framefx/install.sh`.
4. Перезапустите SteamVR. Панель FrameFX регистрируется в SteamVR, но
   **сама не запускается**: включайте её сами (в настройках SteamVR среди
   оверлеев при запуске или командой `~/.local/share/framefx/framefx-overlay`).
   Слой работает и без запущенной панели, с последними сохранёнными настройками.
   После установки обработка выключена.

## Что FrameFX оставляет на шлеме

Только это, без root и без изменений системного раздела:

| Что | Где |
|---|---|
| Всё своё: программа, настройки (`user/`), журналы (`logs/`) | `~/.local/share/framefx/` |
| Манифест слоя | `~/.local/share/vulkan/implicit_layer.d/VkLayer_framefx.json` |
| Регистрация панели | одна строка в `~/.config/openvr/config/appconfig.json` |
| Ярлык (меню «+» в Steam Frame, меню приложений) | `~/.local/share/applications/framefx.desktop` |
| Ярлык на рабочем столе | `~/Desktop/FrameFX.desktop` |
| Общее состояние в памяти (исчезает после перезагрузки) | `/run/user/1000/framefx/` |

Установочный архив распаковывается в `/tmp` (оперативная память) и удаляется
сразу после установки.

**Удаление убирает всё перечисленное**, включая настройки, запись в
`appconfig.json`, ключ FrameFX в `steamvr.vrsettings` и журнал SteamVR
`vrclient_framefx-overlay.txt`:

```powershell
.\packaging\deploy.ps1 -Uninstall
```

На самом шлеме: `bash ~/.local/share/framefx/install.sh --uninstall`
(с `--keep-settings`, чтобы оставить настройки).

## Защита

* **Аварийный выключатель:** `bash ~/.local/share/framefx/install.sh --disable`
  (создаёт `~/.local/share/framefx/user/disable`), потом перезапустите SteamVR.
  Включить обратно: `--enable`. Ещё один вариант — переменная `FRAMEFX_DISABLE=1`.
* **Защита от падений:** если SteamVR трижды подряд не продержался примерно
  900 кадров с FrameFX, слой перестаёт работать до `--enable`. Это важно:
  `steamvr-health-check` после серии падений SteamVR может удалить `~/.local/share/Steam`.
* При любой ошибке настройки swapchain он остаётся необработанным.

## Нагрузка

Один проход: чтение и запись кадра (около 75 МБ на кадр при 2×2160²).
Расчётно 0.8–1.5 мс GPU на кадр. Реальное время панель показывает в
строке «GPU … ms/кадр». Выключенные эффекты почти ничего не стоят. Если
выключить обработку в панели, проход остаётся (копия кадра). Чтобы не тратить
вообще ничего, используйте аварийный выключатель.

## Отладка

| Переменная | Назначение |
|---|---|
| `FRAMEFX_TARGETS=vrcompositor,vkcube` | В каких процессах включать слой (можно проверить на обычном Linux-ПК на `vkcube`) |
| `FRAMEFX_FORCE=1` | Включить в любом процессе |
| `FRAMEFX_EYES=1\|2` | Принудительно задать раскладку глаз (иначе определяется по пропорциям кадра) |
| `FRAMEFX_OPENVR_LIB=/path/libopenvr_api.so` | Путь к рантайму OpenVR для оверлея |
| `FRAMEFX_OVERLAY_RAW=1` | Отдавать панель через `SetOverlayRaw` вместо GL-текстуры |
| `FRAMEFX_MOUSE_FLIP=0` | Если курсор в панели перевёрнут по вертикали |

## Что ещё не проверено на железе

* Что `vrcompositor` выводит кадр через `vkQueuePresentKHR`, а не напрямую через DRM.
  Это проверяет этап 0, а после установки — строка `managing swapchain` в `layer.log`.
* Что `vrcompositor` видит неявные слои из `~/.local/share/vulkan/implicit_layer.d`,
  даже если запущен в контейнере.
* Раскладка глаз в кадре: одна картинка «бок о бок» или отдельный swapchain на каждый глаз.
* Принимает ли SteamVR GLES-текстуру оверлея. Если нет, панель сама переключится на `SetOverlayRaw`.
