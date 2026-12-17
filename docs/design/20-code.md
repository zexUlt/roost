# 20. Код

Правила кода roost, которым следует код, но которые до сих пор нигде не были записаны. У каждого правила — один-два образца в коде: новый код пишется по образцу, а не по памяти. Правило без образца сюда не попадает.

## Что записано в другом месте

| что | где |
|---|---|
| нейминг C++ и QML | CLAUDE.md, «Нейминг»; `.clang-tidy` в корне, `src/qml_api/.clang-tidy`, `plugins/sessions/qml_types/.clang-tidy`; гейт `tools/check_naming.sh` |
| форматирование | `.clang-format` (clang-format той же версии, что в `ci.yml`), `qmlformat`; хук `tools/git-hooks/pre-commit` форматирует C++ при коммите |
| тесты | `.claude/rules/tests.md` |
| потоки и TSan | `.claude/rules/threads.md` |
| документы | `.claude/rules/docs.md` |
| цвета, размеры, шрифты QML | 18-style.md; литерал цвета в QML ловит `tools/check_qml_colors.sh`, отступ не из сетки 4 — `tools/check_qml_grid.sh` |
| поведение интерфейса, клавиши | 19-ux.md, 16-keymap.md |
| сборка, пресеты, CI | 11-build.md |
| протокол, коды ошибок JSON-RPC | 04-protocol.md |
| API плагинов, нативные плагины | 05-plugins.md, ADR 013 |

## Ошибки

- Ожидаемый сбой (вход, файл, сеть, процесс, окружение) возвращается значением: `std::expected<T, QString>`, а не исключением и не флагом. Решает вызывающий. Образцы: `ConfigDirectory` и `SaveOwnerOnly` (`src/core/store.hpp:15-24`), `VerifySums` и соседние (`src/core/update_verify.hpp:24-44`).
- Текст ошибки — по-английски, без точки в конце: что не удалось, с каким объектом и почему. Причину ОС приклеивают через двоеточие. Вызывающий добавляет к тексту своё, а не заменяет его. Текст, который станет частью чужого, начинается со строчной: `cannot write %1: %2` (`src/core/store.cpp:141-143`). Текст, который окно показывает сам по себе, начинается с заглавной: `Could not start roostd: %1` (`src/roost/daemon_launcher.cpp:138`). Стандартные тексты JSON-RPC (`Parse error`, `Internal error: …`, `src/core/rpc.cpp:222`) пишутся как в спецификации.
- Ответ метода API — `rpc::Result` (`std::expected<Value, Error>`, `src/core/rpc.hpp:92`) с кодом JSON-RPC (`EErrorCode`, `src/core/rpc.hpp:23-38`; коды приложения — 04-protocol.md). Текст отказа говорит, чего метод ждал: `claude.respawn takes {session}: a session id` (`plugins/claude/backend/adapter.cpp:333-336`).
- Код roost исключений не бросает. Ловят их только на границе с чужим кодом, который может бросить:
  - обработчик метода API: вызов (`src/core/rpc.cpp:381`, в плагинах — `plugins/common/json_rpc.cpp:90`) и `QFuture`, завершённый исключением (`Settle`, `src/core/rpc.cpp:217-230`);
  - входы C ABI в обёртке SDK: конструктор плагина и его обратные вызовы (`ReportException`, `sdk/include/roost/plugin.hpp:266`, вызов — `:313`); через границу C ABI исключение не проходит (`sdk/include/roost/plugin.h:58-59`).
- Ошибка программиста (нарушенный инвариант) — `Q_ASSERT`, только в отладочной сборке: регистрация метода при старте (`plugins/claude/backend/adapter.cpp:210`, `src/roostd/keymap_service.cpp:276`). Вызов сервиса API не из GUI-потока ловит `CheckThread`: в отладочной сборке он зовёт заменяемый обработчик, по умолчанию `qFatal` (`src/api/thread_check.hpp:9-23`).

Цена: каждый вызов проверяет результат, и `std::expected` растёт по сигнатурам. Отвергнуто: исключения. Исключение из слота, который вызвал Qt, — неопределённое поведение (https://doc.qt.io/qt-6/exceptionsafety.html), через C ABI плагинов его не передать, а в сигнатуре не видно, что функция может не сработать.

### Как сбой доходит до человека

| сбой | куда | образец |
|---|---|---|
| конфиг, манифест, клавиша, плагин: что-то не действует, пока причина не исправлена | полоса проблем окна: текст `<что> is ignored: <причина>` и, если есть, что действует вместо | `shownProblems`, `src/roost/Main.qml:30-39`; тексты — 16-keymap.md, конец раздела «Кто читает и кто исполняет» |
| команда, которую человек запустил в панели | сообщение в этой панели | `showNotice` (итог гаснет), `showError` (ошибка остаётся), `plugins/sessions/qml/SessionsPanel.qml:1042-1060` |
| действие в диалоге | причина в самом диалоге, диалог остаётся открытым | `KeyCaptureDialog` (16-keymap.md, «Окно настроек как автор») |
| сбой без того, кто ждёт ответа | журнал | `answer` без колбэка, `src/qml_api/js_callback.cpp:53-60` |

Правила поведения этих мест — 19-ux.md, «Сообщения».

## Журнал

- Уровень по последствию:
  - `qCritical` — процесс не может продолжать: `roostd` без каталога конфига выходит с 1 (`src/roostd/main.cpp:138-142`), смоук окна не дождался кадра (`src/roost/main.cpp:65`);
  - `qWarning` — сбой обработан, что-то потеряно или пропущено (`src/api/bus_service.cpp:199`, `src/qml_api/logs.cpp:121`);
  - `qInfo` — факт жизненного цикла: слушает сокет, загружено N плагинов, установлена версия (`src/roostd/main.cpp:163`, `:180`; `src/qml_api/updates.cpp:583`);
  - `qDebug` — ожидаемый и не требующий действия сбой: повтор подключения (`src/api/api.cpp:106-110`), неудачный прогрев сессии (`src/terminal/warm_terminals.cpp:136-138`);
  - `qFatal` — только из проверки потока (`src/api/thread_check.cpp:13`).
- Строка говорит, что случилось, и после `;` — что из этого следует: `bus.subscribe %s failed: %s; its listeners are dropped` (`src/api/bus_service.cpp:199`), `roost: Roost.logs attached twice; ignored` (`src/qml_api/logs.cpp:121`).
- Повторяющийся сбой пишется один раз. Первый обрыв связи становится сигналом и баннером, следующие попытки идут в `qDebug` (`src/api/api.cpp:106-110`). Проблема `keymap.json` пишется, только если её не было в прежнем списке (16-keymap.md, конец раздела «Кто читает и кто исполняет»).
- Подробный журнал подсистемы — своя категория `Q_LOGGING_CATEGORY` с порогом `QtInfoMsg`, чтобы `qCDebug` включался правилом `QT_LOGGING_RULES`, не засоряя журнал: `roost.terminal` (`src/qml_api/terminal_item.cpp:62`), `roost.window` (`src/roost/window_log.cpp:20`).
- Куда пишется журнал и как устроена строка: `InstallLogHandler` (`src/core/log_handler.hpp`), файлы — README, «Logs». Нативный плагин пишет через `host->log` с уровнями `ROOST_LOG_*` (`sdk/include/roost/plugin.h`).

## Владение и время жизни

- `QObject`, которым владеет другой `QObject`, создаётся с родителем и родителем удаляется: `Process_(new QProcess(this))` (`src/core/pty.cpp:64`), `Socket_(new QLocalSocket(this))` (`src/core/rpc_client.cpp:68`).
- Ссылка на `QObject`, которым владеет кто-то другой, — `QPointer`: он обнуляется, когда объект удалён. `Pane_` (`src/qml_api/terminal_item.hpp:284-285`), слабая ссылка на последнюю панель в фокусе (`LastFocused_`, `src/api/command_service.hpp:80-81`).
- Объект без родителя-`QObject` или с важным порядком разрушения — член `std::unique_ptr`. Порядок объявления задаёт обратный порядок разрушения и пишется в комментарии: `Subscribed_` и `Bridges_` уходят раньше `Backends_` (`src/roostd/plugins.hpp:160-166`).
- Тип чужой библиотеки не виден в заголовке: состояние лежит за `std::unique_ptr<State>` (`src/core/vt_terminal.hpp:171-179`: хэндл libghostty-vt).
- `std::shared_ptr` — только там, где у объекта нет одного владельца: сессия терминала, которую держат поток ввода-вывода и окно (`OpenedSession`, `src/terminal/io_thread.hpp:26-30`), слушатель, который может отписаться, пока выполняется (`src/core/bus.hpp:61-64`), или флаг, который делят поток и его обратный вызов (`Acks_`, `src/terminal/io_thread.hpp:152`).
- Асинхронный ответ привязан к объекту-контексту и пропадает вместе с ним: `.then(this, …)` (`src/api/command_service.cpp:98`), `context` у `answerLater` и `callMethod` (`src/qml_api/js_callback.hpp:35-54`).

## Граница C++ и QML

- Что видит QML плагинов и окна — модуль `Roost.Api`, `src/qml_api/`. Методы, свойства и сигналы там в camelCase, как требует QML (`src/qml_api/.clang-tidy:1-14`).
- Тип только для QML окна — модуль `Roost.Shell`, `src/roost/`. Его методы тоже в camelCase, а проверку имён в объявлении снимает `NOLINTBEGIN(readability-identifier-naming)` (`src/roost/key_chords.hpp:23`).
- Тип плагина для его QML — в `plugins/<id>/qml_types/` без зависимости от QtQml, а регистрация — отдельно, в `plugins/<id>/module/`, через `QML_FOREIGN` (`plugins/logs/module/log_model_foreign.hpp:10-16`).
- Вызов из QML отвечает колбэком `callback(error, result)`, всегда из цикла событий и никогда внутри вызывающего. Колбэк не вызывается, если его контекст уже удалён (`src/qml_api/js_callback.hpp:25-54`). Сбой без колбэка и исключение в колбэке уходят в журнал предупреждением. Команду, которую запускает человек, QML зовёт как `Roost.commands.runByPerson(command)`: её сбой идёт в полосу проблем окна (19-ux.md, «Сообщения»), в журнал только отладочной строкой.
- Элемент QML, который читает тест, получает `objectName`, и тест ищет его по имени, а не по устройству дерева: `confirmDialog` (`src/qml_api/ConfirmDialog.qml:23`, тест — `tests/roost/layout_reset_undo_test.cpp:182`), `sessionsNotice` (`plugins/sessions/qml/SessionsPanel.qml:2940`, тест — `tests/roost/sessions_commands_test.cpp:244`).
- Комментарий в начале файла QML говорит, что это за компонент и что он делает сам, а что оставляет вызывающему (`src/qml_api/ConfirmDialog.qml:6-11`).

Цена: два модуля QML в окне и `NOLINT` на типах `Roost.Shell`. Отвергнуто: всё окно в `Roost.Api`. Тогда типы, нужные только оболочке, стали бы API плагинов.

## API плагинов и SDK

- Встроенный плагин пользуется только публичным API, как сторонний: цель под `plugins/` линкует Qt, SDK, системные фреймворки и свои цели, но ничего не берёт из `src/`. Это проверяет `cmake/PluginGate.cmake` при конфигурации, а его самопроверку — `tools/check_plugin_links.sh` (`:2-5`).
- C ABI (`sdk/include/roost/plugin.h:24-37`):
  - первые четыре поля `roost_plugin_info` заморожены;
  - таблицы функций только дописываются в конец, а читатель проверяет поле через `ROOST_HAS_FIELD`;
  - несовместимое изменение — новая структура `_v2` рядом, а не правка старой;
  - память освобождает та сторона, что её выделила.
- Пока major SDK 0, заголовок не компилируется без `ROOST_SDK_UNSTABLE_API`, а `roostd` грузит плагин только с тем же minor (`sdk/include/roost/plugin.h:35-37`, `:66-68`).
- Правка `plugin.h` идёт вместе с:
  - строкой для новой структуры или typedef в `sdk/abi/abi_surface.c` — без неё гейт `sdk-abi` тип не сравнит, и его самопроверка падает (`tools/check_sdk_abi.sh:14-16`);
  - обновлением `tests/fixtures/sdk/layout-<версия>.txt` (11-build.md, пункт «Тесты SDK», `sdk_layout_test`).

## Файлы

- Пара `.hpp` и `.cpp` с именем snake_case. Заголовок без своего `.cpp` — только интерфейс, у которого своя реализация на каждую платформу (`src/qml_api/update_install.hpp`, пункт о платформах ниже). Заголовок начинается с `#pragma once`. Файл `.cpp` первым включает свой заголовок, затем идут блоки через пустую строку: Qt (`<Q…>`), стандартная библиотека (`<…>`), свои заголовки путём от `src/` (`"core/store.hpp"`). Образцы: `src/core/store.cpp:1-9`, `src/roost/palette_model.cpp:1-12`. Блоки расставляют руками: `.clang-format` их сохраняет (`IncludeBlocks: Preserve`).
- Всё в `namespace roost` (подсистемы — `roost::api`, `roost::logs`). Помощники `.cpp` — в безымянном пространстве имён внутри него (`src/core/store.cpp:11-13`).
- Реализация, которая целиком разная на macOS и Linux, — отдельный файл на платформу, а выбирает его CMake (`src/qml_api/CMakeLists.txt:41-47`: `update_install_macos.cpp`, `update_install_appimage.cpp`, `update_install_unsupported.cpp`). Решение, которое зависит от платформы, получает её аргументом, чтобы один тестовый бинарь проверил обе: `EPlatform` и `HostPlatform()` (`src/core/key_chord.hpp:14-22`). `#ifdef` — только на несколько строк.
- Документ состояния пишется через `SaveOwnerOnly`: временный файл и `rename`, каталог 0700, файл 0600 (`src/core/store.cpp:123-160`, второй пользователь — `src/roostd/keymap_service.cpp:503`).
- Гейт CI проверяет сам себя: чистый случай проходит, а каждое нарушение падает с названной причиной. Так гейт, который отвергает всё или ничего не смотрит, не пройдёт сам (`tools/check_plugin_links.sh:7-17`, `tools/check_sdk_abi.sh:8-16`).

## Комментарии

- По-английски, полными предложениями. Кириллица в коде — только цитата: название раздела документа (`src/api/api.hpp:41`) или тестовая строка.
- Комментарий объясняет контракт и причину, а не пересказывает код. Контракт пишется у объявления в заголовке: что функция делает, когда отказывает и почему так. Пример: «Lowercase only: on a case-insensitive file system "Claude" and "claude" would be one file» (`src/core/store.hpp:39-42`).
- Решение, описанное в документе, получает ссылку `design.md §N` (`src/core/store.hpp:11`). Если раздел длинный, к номеру добавляют название подраздела в кавычках (`src/api/api.hpp:41`). Ссылка — всегда в этой форме, а не именем файла (`06-panels.md`). Исключение — публичные файлы `sdk/`: их читает сторонний автор плагина без дерева исходников, поэтому там путь, который можно открыть (`docs/design/05-plugins.md`).
- Известный долг — `TODO #<ишью>` с тем, что надо сделать. `TODO` без ишью не пишется.
