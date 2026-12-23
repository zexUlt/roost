# Разбор существующих решений

Что уже сделано в этой области, что из этого работает, и на какие грабли наступили до нас. Документ — рабочий справочник при написании кода roost, а не обзор ради обзора.

Ссылки даны как `путь:строка` относительно корня соответствующего проекта. Изученные версии:

| Проект | Коммит | Дата | Роль в разборе |
|---|---|---|---|
| прежний TUI (приватный) | — | 2026-11-12 | прямой предшественник, источник фич и тестов |
| [ghostty](https://github.com/ghostty-org/ghostty) (libghostty-vt) | `7fa26e8` | 2026-11-14 | эмулятор терминала roost |
| [agterm](https://github.com/umputun/agterm) | `c32ebec` | 2026-11-15 | ближайший по UX: сайдбар сессий, хуки статуса |
| [herdr](https://github.com/herdrdev/herdr) | `ee5bfb5` | 2026-10-29 | плагины, детект состояний, libghostty-vt в Rust |
| [codex](https://github.com/openai/codex) | `ee344ca` | 2026-11-15 | только `codex-rs/app-server/README.md` |
| [ghostty](https://github.com/ghostty-org/ghostty) (вставка, macOS) | `0d43d59` | 2026-11-29 | только `macos/.../NSPasteboard+Extension.swift`, `Ghostty.Shell.swift`, `src/Surface.zig` (03-terminal.md, «Ввод», абзац «Вставка») |
| [iTerm2](https://github.com/gnachman/iTerm2) | `67396d1` | 2026-11-29 | только вставка файла и картинки (03-terminal.md, «Ввод», абзац «Вставка») |
| [codex](https://github.com/openai/codex) (вставка) | `8b2a4a4` | 2026-11-29 | только `codex-rs/tui/src/keymap.rs`, `clipboard_paste.rs` (03-terminal.md, «Ввод», абзац «Вставка») |
| Claude Code + [Agent SDK](https://github.com/anthropics/claude-agent-sdk-typescript) | Claude Code 2.1.325; SDK npm 0.3.346, PyPI 0.2.193 | 2026-12-12 | только чтение транскрипта сессии (§4.1) |
| [claude-agent-acp](https://github.com/agentclientprotocol/claude-agent-acp) | `2a7e145` (0.117.1) | 2026-12-11 | ACP-адаптер Claude, `_session/read` (§6) |
| [agent-client-protocol](https://github.com/agentclientprotocol/agent-client-protocol) | `6cfd016` | 2026-12-11 | спецификация ACP v1 (§6) |
| [zed](https://github.com/zed-industries/zed) | `7d0c075` | 2026-12-12 | только `crates/agent_servers`, `crates/project/src/agent_*` (§6) |
| Claude Code для VS Code (`anthropic.claude-code`) | VSIX 2.1.346, win32-x64 | 2026-12-12 | только `extension/package.json`, `extension/extension.js` (§6) |
| [claudecode.nvim](https://github.com/coder/claudecode.nvim) | `591e2c8` | 2026-12-11 | §6 |
| [avante.nvim](https://github.com/yetone/avante.nvim) | `ca06d15` | 2026-12-08 | §6 |
| [codecompanion.nvim](https://github.com/olimorris/codecompanion.nvim) | `aa3b23e` | 2026-12-07 | §6 |
| [agent-shell](https://github.com/xenodium/agent-shell), [acp.el](https://github.com/xenodium/acp.el) | `59d2cd7`, `d88257a` | 2026-12-11 | §6 |
| [claude-code-ide.el](https://github.com/manzaltu/claude-code-ide.el) | `3e742ae` | 2026-11-20 | §6 |
| [claude-code.el](https://github.com/stevemolitor/claude-code.el) | `03199df` | 2026-04-30 | §6 |
| [opcode](https://github.com/winfunc/opcode) | `c24004d` | 2026-11-06 | §6 |
| [crystal](https://github.com/stravu/crystal) | `1e18e0b` | 2026-02-26 | §6 |
| [claudecodeui](https://github.com/siteboon/claudecodeui) | `5223ff3` | 2026-12-10 | §6 |
| [claude-code-viewer](https://github.com/d-kimuson/claude-code-viewer) | `9367cf0` | 2026-08-18 | §6 |
| [happy-cli](https://github.com/slopus/happy-cli) | `c2bacb3` | 2026-02-13 | §6 |
| [qtbase](https://github.com/qt/qtbase) | `d8133df` | 2026-11-15 | только платформа `offscreen` |
| [qtdeclarative](https://github.com/qt/qtdeclarative) | `aa3b2a9` | 2026-11-15 | только выбор бэкенда и цикла рендера |

Остальные проекты (Wave, Paradev, runner, sheprd, Zed вне §6, xterm.js, Dear ImGui, ImHex, Slint, RmlUi) не клонировались: сведения о них взяты из README, документации и issue по ссылкам ниже и помечены так, где это существенно.

---

## 1. Прежний TUI и Claude Code

### 1.1 Как устроен прежний TUI

Python TUI, 2638 строк. Слева список сессий по категориям, справа живой TUI выбранной сессии.

- Сессии берутся из `claude agents --json --all`, опрос по таймеру.
- Выбранная сессия — `claude attach <id>` в PTY, экран держит свой эмулятор `vterm.py` (623 строки).
- Активная сессия одна: `self.session = Session(...)`, переключение — новый attach.
- Состояние — JSON в каталоге конфигурации, путь переопределяется переменной окружения, этим пользуются тесты.
- Уведомления через `osascript`, `terminal-notifier`, `notify-send` или свою команду; PR по worktree через `gh pr view --json`; keep-awake через `caffeinate -is -w <pid>`.

### 1.2 Что сделано правильно

- Ничего не нужно регистрировать руками: всё, что запущено через `claude --bg`, появляется в списке само. Этого нет ни у agterm, ни у herdr (§3).
- Родной TUI Claude вместо своего чата: пользователь не теряет ни одной функции Claude Code.
- Всё с клавиатуры: категории, пины, архив, переходы.
- Тесты на каждую фичу (`tests/test_*.py`, 15 файлов) и изоляция от настоящего конфига через переменную окружения.

### 1.3 Где болит

- Холодный attach при каждом переключении. Замер на 13 фоновых сессиях, 160×45, ответы на запросы терминала через `vterm.py`, сессии без ввода:

```
первый прогон                      повторный
e1e73b0e  first=133  full=922 ms   first=133 full=136 ms
5eaf2a90  first=135  full=556 ms
6b1bf0c9  first=151  full=629 ms
13444260  first=138  full=807 ms   first=134 full=137 ms
d0d2ebbc  first=136  full=252 ms   first=152 full=155 ms
claude --version: 7–8 ms
```

`first` — первый байт после `fork`, `full` — последний байт перед 400 мс тишины. Вывод: 130 мс уходят на запуск attach и подключение к демону Claude, а не на отрисовку; лечится только держанием attach открытым.

- Память: 13 фоновых сессий Claude — 2161 МБ RSS (около 166 МБ на сессию), один `claude attach` — 59–126 МБ. Для сравнения, Electron-приложение (Obsidian) в простое — 149 МБ. Мерилось через `ps -o rss`.
- `vterm.py` на Python: разбор в том же потоке, что и UI, и собственный эмулятор с дырами в покрытии VT.
- TUI внутри терминала: нет панелей, нет плагинов, раскладка фиксирована.

### 1.4 Что забираем

Источник сессий (`claude agents --json`), модель категорий, пинов, архива и непрочитанных, тексты и переходы уведомлений, поиск PR, keep-awake, тесты как спецификацию. Не забираем `vterm.py` и холодный attach.

### 1.5 Attach при stop, respawn и rm

Проверено на живом `claude attach` в PTY, claude 2.1.325, macOS. Все три команды сами завершаются с кодом 0 за 0,2–0,6 с, stdout `stopped <id>`, `respawned <id>`, `removed <id>`. Живой attach выходит сам, примерно через 0,5 с после начала команды, независимо от её длительности: он замечает конец сессии, а не получает сигнал от команды.

| Команда | Код attach | stderr attach |
|---|---|---|
| `claude stop <id>` | 0 | ``Session <id> has exited — run `claude attach <id>` to resume it.`` |
| `claude respawn <id>` | 0 | то же, что после stop |
| `claude rm <id>` | 0 | `Session <id> has exited.` |

- `claude attach <id>` после `rm`: код 1, stderr `No job matching '<id>'. Run 'claude agents' to list running sessions.`
- `rm` живой сессии, занятой или простаивающей, не отказывает без `stop`: останавливает и удаляет. Каталог `~/.claude/jobs/<id>` исчезает, транскрипт остаётся.
- `stop`, `rm` и `respawn` на удалённом id: код 1, stdout пуст. stderr у `stop` — `No job matching '<id>'. Run 'claude agents' to list running sessions.`, у `rm` и `respawn` — `No job matching '<id>'`.
- `respawn` оставляет id и исходные флаги (`--model`, `--effort`, `-n`), меняются pid и `startedAt`. Сразу после него `status` равен `null`, `idle` — через ~3 с.
- `claude agents --json --all` после `stop`: сессия в списке, без `pid` и `status`, `state` равен `done`. Без `--all` её нет. После `rm` сессии нет и с `--all`.

Для roost:

- Окну и демону не нужно закрывать attach перед `stop` или `rm`: он выходит сам с кодом 0.
- Тёплая сессия `roostd` заканчивается по выходу attach; при `rm` ещё и по `session.removed` из `sessions.list`.
- Не проверено: `respawn --all`, Linux, отказ `rm` для сессии с worktree (`--discard-unpushed`, `--force-remove-worktree`), `stop` уже остановленной сессии.

---

## 2. libghostty-vt

### 2.1 Что даёт

C API к ядру эмулятора Ghostty: разбор VT, экран и scrollback, render state для рендерера, энкодеры клавиш и мыши, formatter, снимки. Рендера и PTY нет. Заголовки — `include/ghostty/vt/*.h`, сборка — Zig, `minimum_zig_version = "0.17.1"` (`build.zig.zon:7`).

### 2.2 Потоки

- Терминал не потокобезопасен: «This function is not thread-safe with other operations on the same terminal. You must serialize it with writes, rendering, searches, and other terminal access» (`include/ghostty/vt/terminal.h:3494-3496`, сказано о сжатии scrollback; общего заявления о потокобезопасности в заголовках не нашёл, вывод — сериализовать всё).
- Обновление render state двухфазное ровно под схему «поток ввода-вывода плюс поток рендера»: под локом нужна только `ghostty_render_state_begin_update`, а `end_update` «exclusively reads and writes memory owned by the render state, so it is safe to call while the terminal is being modified» (`include/ghostty/vt/render.h:668-678`). `ghostty_render_state_update` — обе фазы подряд (`render.h:645-654`).
- Колбэки ввода-вывода вызываются синхронно в вызывающем потоке (`include/ghostty/vt/io.h:57`).

### 2.3 Снимок

`include/ghostty/vt/snapshot.h` кодирует и восстанавливает полное состояние терминала в бинарном формате. Формат версионируется отдельно и «isn't covered by the ABI promise» (`snapshot.h:31-32`). Терминал кодируется без continuation tracking, только если VT-парсер и декодер UTF-8 в ground-состоянии; иначе нужен `GHOSTTY_TERMINAL_OPT_CONTINUATION_MAX_BYTES`, включённый до записи, или вызов вернёт `GHOSTTY_INVALID_VALUE` (`snapshot.h:400-403`). Вывод: снимок годится для передачи между процессами одной сборки, но не для хранения между версиями.

### 2.4 Как подключают другие

| Проект | Как | Где |
|---|---|---|
| herdr | исходники в `vendor/libghostty-vt`, коммит записан в `vendor/libghostty-vt.vendor.json`, свой Rust-крейт со сборкой через Zig | `crates/ghostty-vt/build.rs:35-46` |
| agterm | `GhosttyKit.xcframework` (весь libghostty с рендером, не только vt), мост адаптирован из macterm | `ARCHITECTURE.md:26` |

Вывод для roost: вендорить исходники, как herdr, надёжнее `FetchContent` с `GIT_TAG main` — сборка не зависит от сети и от движения ветки. Решение в design.md: FetchContent на зафиксированном коммите; вендоринг — запасной вариант, если CI упрётся в сеть.

### 2.5 Память терминала

Метод: `TerminalSession` 200×50, как в окне (терминал, render state, мьютекс); N штук в одном процессе, рост `phys_footprint` и RSS делится на N. Поток — раскрашенные строки (SGR truecolor и 256, bold/dim/italic, CJK, emoji), scrollback наполняется, пока размер не перестанет расти. Три отдельных запуска при N = 20, плюс N = 1 и N = 100.

| Состояние (N = 20) | footprint, МиБ | RSS, МиБ |
|---|---|---|
| создан | 0,03 | 0,05 |
| экран 200×50 текста со стилями | 0,17 | 0,60 |
| scrollback полон | 0,7–0,85 | 1,2 |
| после одного `begin_update`/`end_update` | 1,55 | 1,97 |

Цифра на сессию зависит от N: после первого update footprint на сессию 3,97 МиБ при N = 1, 1,55 при N = 20, 1,47 при N = 100 — в малых N сидит доля постоянных расходов процесса. Предельная цена ещё одной сессии — около 1,5 МиБ.

Лимит scrollback в roost не задан, действует умолчание библиотеки: `max_scrollback_bytes = 10_000` без лимита по строкам (`src/terminal/Terminal.zig:289`, `include/ghostty/vt/terminal.h`, `GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES`). История режется целыми страницами (`std_capacity` 215×215 ячеек, `src/terminal/page.zig:2038`), поэтому строк в терминале то больше, то меньше на страницу: от ~265 до ~475 вместе с экраном, то есть от ~215 до ~425 строк истории. Footprint в строке «scrollback полон» зависит от того, в какой точке этой пилы остановился поток (разброс ±0,06 МиБ при сдвиге потока на 250 строк). Для оболочек окна лимит задан (`shellScrollbackLines`, design.md §3): `VtTerminal::SetScrollbackLines` ставит `GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES` и снимает байтовый лимит (`include/ghostty/vt/terminal.h`; без этого байтовый лимит в 10 000 байт режет историю первым). Снимок несёт лимит: восстановленный терминал после ещё 30 000 строк держит те же ~20 000 (`tests/core/vt_terminal_test.cpp`).

Память при заданном лимите (один `TerminalSession` 200×50, тот же поток строк, `terminal_memory 1 <строк>`; dev-сборка, библиотека `-Doptimize=ReleaseSafe`, arm64, macOS 26.7; footprint после наполнения истории, МиБ):

| лимит строк | строк в терминале | footprint, МиБ | на строку истории, КиБ |
|---|---|---|---|
| умолчание библиотеки | 476 | 4,5 | — |
| 10 000 | 10 045 | 51,1 | 4,9 |
| 100 000 | 100 048 | 468,7 | 4,7 |

Рост линейный: около 4,7–4,9 КиБ на строку для строк в 200 колонок с частой сменой стиля, то есть худший случай; 1 000 000 строк не мерился, по линии это около 4,6 ГиБ на терминал. Оболочка держит такой терминал дважды: в `roostd` и в окне. Поэтому умолчание — 10 000 строк (около 50 МиБ на сторону в худшем случае), а 100 000 включается ключом. Снимок такой истории может не влезть в кадр в 16 МиБ (`MAX_FRAME_LENGTH`): строки в 40 цветных ячеек, 100 000 штук, не влезают (`tests/terminal/io_thread_test.cpp`, `ASnapshotLargerThanAFrameIsCutToFit`); `roostd` тогда урезает историю.

Сборка: release, arm64, macOS 26.7, libghostty-vt `vt-1.0.1` (`cmake/ghostty.cmake`). Запуск: `cmake --build build/release --target terminal_memory && build/release/bin/terminal_memory <N>`, исходник `tests/bench/terminal_memory.cpp`, в ctest не входит.

Вывод: сам терминал стоит окну около 1,5 МиБ на тёплую сессию при умолчании scrollback; четыре тёплые — около 6 МиБ. Это только терминал и render state: память Qt, scene graph и GPU-ресурсов окна на сессию здесь не мерилась, и с attach в `roostd` (§1.3) сравнивать её напрямую нельзя.

Прирост на первом update (около 0,8 МиБ) остаётся, пока жива сессия; чем он занят, не разбиралось.

---

## 3. Соседи

### 3.1 agterm

Swift, MIT, только macOS 14+. Нативные панели на libghostty, сайдбар по рабочим пространствам с глифами active/blocked/completed и счётчиками непрочитанного.

- Что сделано правильно: модель отделена от UI — `agtermCore` не импортирует ни GhosttyKit, ни AppKit и тестируется без хоста (`ARCHITECTURE.md:9`). Установщик хуков идемпотентен и делает `.bak` чужих конфигов (`agterm/agterm/AgentHooksInstaller.swift:3-13`).
- Где болит для нас: только macOS; сессии добавляются вручную, фоновые сессии Claude сами не подхватываются; хоткеев для переключения и раскладки по категориям не хватает (по опыту использования, не по коду).
- Хуки: пять хуков Claude Code в `~/.claude/settings.json`, шесть хуков Codex в `$CODEX_HOME/config.toml`, расширения Pi и OpenCode, плюс строка `source` в `~/.zshrc`/`~/.bashrc`/fish (`AgentHooksInstaller.swift:3-10`). Это ровно то вмешательство в чужие конфиги, которое roost делает только по согласию.

### 3.2 herdr

Rust, Apache-2.0, TUI-мультиплексор с сервером, переживающим клиента. Тоже на libghostty-vt (§2.4).

- Состояние агента — по тексту внизу экрана: «Agent state detection via terminal tail pattern matching» (`src/detect/mod.rs:1-4`), состояния `Idle`, `Working`, `Blocked`, `Unknown` (`src/detect/mod.rs:11-20`), шаблоны на агента в `src/detect/manifests/*.toml` (claude, codex, gemini, cursor и др.).
- Плагины: каталог с `herdr-plugin.toml` (`src/app/api/plugins/manifest.rs:124`), управляемые установки из GitHub (`src/plugin_paths.rs:5-13`).
- Что забираем: детект по экрану как запасной источник состояния для агентов без API и хуков. У Claude есть `claude agents --json`, ему это не нужно.
- Чего нет: UI плагинов (это TUI), десктопного окна.

### 3.3 Остальные

Сведения из README и документации, код не читался.

| Проект | Стек, лицензия | Чем полезен | Почему не форк |
|---|---|---|---|
| Wave Terminal | Go + Electron + xterm.js, Apache-2.0 | блоки и вкладки, SSH, бейджи от хуков Claude через `wsh badge` | плагинов нет, только JSON-настройка встроенных блоков (https://docs.waveterm.dev/customwidgets) |
| Paradev (бывш. Superset) | Electron/React, MIT | worktree и терминал на задачу, 20+ агентов | Linux экспериментальный, система плагинов не проверена |
| runner | Rust, GPUI, MIT | демон `runnerd` держит агентов в PTY на `alacritty_terminal` | Linux в бете, о плагинах в README ничего |
| sheprd | Rust, GPUI, Apache-2.0 | GPUI-клиент к демону herdr, расширения на Luau | привязан к herdr |
| Nimbalyst | Electron/React, MIT | контракт `EditorHost` для панелей-расширений | свой UI вместо TUI агента |
| Claude Squad | Go, tmux, AGPL-3.0 | worktree на сессию | TUI, AGPL |
| opcode | Tauri, AGPL-3.0 | GUI над Claude Code | только Claude, AGPL, последний релиз 2025-08 |

Ни у одного нет одновременно: автоматического подхвата `claude --bg`, плагинов с UI-панелями поверх настоящего TUI и связей между панелями.

---

## 4. Протоколы агентов

| Агент | Фоновые сессии | Статус | Структурный канал | TUI извне |
|---|---|---|---|---|
| Claude Code | `claude --bg`, `attach`, `agents --json [--all]` (проверено `claude --help`, 2.1.286) | поле `state`: working, blocked, done, failed, stopped; хуки `Notification`, `PermissionRequest`, `Stop` и др. (https://code.claude.com/docs/en/hooks) | `-p --output-format stream-json` | `claude attach` |
| Codex | своего демона сессий нет; `codex app-server` | `item/commandExecution/requestApproval` (`codex-rs/app-server/README.md:9`), `thread/list` (`:28`, `:38`); `thread/status/changed` — не проверено | app-server JSON-RPC | `codex resume` в своём PTY |
| OpenCode | `opencode serve` | SSE `/event`, ответы на разрешения через HTTP (https://opencode.ai/docs/server/) | HTTP + SSE | TUI-клиент к серверу |
| Gemini CLI | нет | хуки (https://geminicli.com/docs/hooks/) | `--output-format stream-json` | только свой PTY |
| ACP | — | `session/list`, запросы разрешений (https://agentclientprotocol.com) | JSON-RPC | не поддерживается: ACP заменяет TUI клиентским UI |

Вывод: ACP как единственный интерфейс не подходит — он не показывает родной TUI и не знает отсоединённых сессий. Годится запасным адаптером для агентов без API богаче.

Открыто: можно ли ответить на запрос разрешения сессии `--bg`, не подключаясь к ней, — не проверено.

### 4.1 Чтение сессии Claude через Agent SDK (замер 2026-12-12)

Версии: Claude Code 2.1.325 (`claude --version`); `@anthropic-ai/claude-agent-sdk` 0.3.346 (npm, внутри Claude Code 2.1.346); `claude-agent-sdk` 0.2.193 (PyPI, внутри тоже 2.1.346); Node v26.14.0, Python 3.14. Сессию с `claude --bg` не запускали: замер шёл на транскрипте сессии, в которой работал автор замера, плюс `claude agents --json`. Всё про запись в PTY и про разрешения — рассуждение, не прогон; помечено ниже.

Что читает SDK (проверено):

- `getSessionMessages(sessionId, {dir?, limit?, offset?, includeSystemMessages?})` / `get_session_messages` читают файл транскрипта `~/.claude/projects/<cwd, где каждый не-алфавитно-цифровой символ заменён на «-»>/<sessionId>.jsonl` (https://code.claude.com/docs/en/agent-sdk/sessions.md, `sdk.d.ts` пакета: `getSessionMessages`). Процесс `claude` для чтения не запускается: чтение отработало и после `npm install --omit=optional`, без нативного бинарника.
- `sessionId` — поле `sessionId` из `claude agents --json` (36 символов). Поле `id` — его первые 8 символов (`sessionId.startsWith(id)` на всех 15 записях). Правило пути проверено: файл нашёлся у 21 из 22 записей `claude agents --json --all`. Если транскрипт сессии сменился, у записи с `pid` `sessionId` — текущий id, а у записи без `pid` — исходный; текущий тогда лежит в `resumeSessionId` файла `~/.claude/jobs/<id>/state.json` (наблюдение на 2.1.355: 6 из 6 записей с процессом и 3 из 3 без него).
- Поля записи `agents --json` в 2.1.325: `cwd, id, kind, name, pid, sessionId, startedAt, state, status`. Значения `state`: `working`, `blocked`, `done`. Поля `waitingFor` нет ни у одной из 15 записей; запись сессии, ждущей разрешения, проверена позже на 2.1.346 (§6.10).
- Для подагента есть `getSubagentMessages(parentSessionId, agentId)`; `session_id` в его сообщениях — id родителя.

Сколько стоит чтение и как скоро видны новые сообщения (замер на живом файле, 735 КБ, 56 сообщений):

| Что | Значение |
|---|---|
| один вызов `getSubagentMessages`, TS | 3–14 мс |
| один вызов `get_subagent_messages`, Python | 17 мс (с запуском интерпретатора не считали) |
| `fs.watch` на файл транскрипта | события приходили на каждую дозапись; после события вызов SDK сразу возвращал на одно сообщение больше (56 → 57 → 58, дозаписи 13 837 и 2 244 байта) |
| опрос SDK | у SDK нет подписки и нет «читать с позиции»; каждый вызов разбирает файл заново (по 6 мс на 735 КБ это не мешает; для файла в десятки МБ не замерялось) |

Вывод: задержка чтения определяется тем, когда Claude дописывает в файл, а не SDK. Запись идёт целым сообщением: один блок содержимого — одна строка файла, у блоков одного ответа один `message.id`. Потока по токенам в файле нет; момент между событием и дозаписью (сколько секунд Claude держит ответ в памяти) не измерялся. Roost может следить за файлом сам: путь известен по `cwd` и `sessionId` из листинга.

Формы сообщений (`tests/fixtures/claude_sdk/`): `{type: user|assistant|system, uuid, session_id, message, parent_tool_use_id, parent_agent_id, timestamp}`; `timestamp` в данных есть, в `SessionMessage` из `sdk.d.ts` — нет. `message` — сырое сообщение Messages API: у пользователя `content` строкой (prompt) или массивом `tool_result {tool_use_id, content, is_error}`; у ассистента массив из одного блока `thinking {thinking, signature}` (в этой записи текст `thinking` пуст, есть только подпись), `text` или `tool_use {id, name, input, caller}`, плюс `usage`, `stop_reason`. В сыром файле кроме `user` и `assistant` лежат записи `attachment`, `api-request`, `api-request-blob`, `api-request-shape`; SDK их отбрасывает (475 КБ файла → 71 КБ сообщений). Сообщений с разрешением и прерыванием в записи нет.

Запись в сессию (рассуждение, живой прогон — в #374):

- Окно уже вставляет в PTY вставку и клавиши: кодирование ESC[200~ … ESC[201~ при включённом режиме приложения — `src/core/vt_terminal.hpp:106`, выбор по `BracketedPaste` — `src/qml_api/terminal_item.cpp:680`. Промпт «вставка + Enter» и Esc для прерывания идут тем же путём, что ввод пользователя в терминальную панель. Ручной прогон (#374, #809, ниже) на claude 2.1.346: вставка и Enter доходят без подтверждения, Esc прерывает ход.
- Появится ли своё сообщение пользователя в чтении — не проверено; по устройству (запись целым сообщением, 3 мс на разбор) ожидаем появление после того, как Claude допишет запись пользователя.

Разрешения (рассуждение, не прогон):

- Ответ на запрос разрешения внутри `query()` SDK (`canUseTool`) работает только для сессии, которую ведёт сам SDK (https://code.claude.com/docs/en/agent-sdk/user-input.md, упомянуто на странице sessions.md); сессией `--bg` владеет демон Claude, и этот канал недоступен.
- Ожидающий запрос в чтении — вероятно, последнее сообщение ассистента с `tool_use`, на которое нет `tool_result`. Это вывод из формы данных: ожидающего разрешения на записи не было, не проверено. Для вопроса `AskUserQuestion` прогон #809 показал обратное: пока вопрос открыт, вызова в транскрипте нет, он появляется после ответа (ниже).
- Ответ клавишами «1»/Enter — не проверено, прогон #809 его не снимал. Esc на вопросе `AskUserQuestion` проверен (#809, ниже): вопрос снимается, карточка `failed`. Чат показывает «Ответьте в терминале» (по `state: blocked` из листинга), кнопок ответа нет.

Формат транскрипта и лицензия:

- Формат записи документирован как внутренний: «The entry format is internal to Claude Code and changes between versions, so scripts that parse these files directly can break on any release» (https://code.claude.com/docs/en/sessions.md, «Where transcripts are stored»). Единственный поддерживаемый интерфейс чтения — SDK; он читает те же файлы и стоит на том же формате.
- Хранение: 30 дней по умолчанию (`cleanupPeriodDays`), `claude rm` транскрипт не удаляет (там же).
- npm-пакет: `"license": "SEE LICENSE IN README.md"`, `LICENSE.md`: «© Anthropic PBC. All rights reserved. Use is subject to the Legal Agreements …», README отсылает к Commercial Terms. Нативный бинарник в `@anthropic-ai/claude-agent-sdk-darwin-arm64` — та же лицензия. PyPI-пакет: MIT (`METADATA`, `licenses/LICENSE`), но колесо несёт тот же бинарник (305 МБ из 306).
- Условия встраивания Claude Code в продукт (https://code.claude.com/docs/en/legal-and-compliance.md): нужен Commercial Terms, бинарник без изменений, пользователь входит со своим ключом или подпиской. Можно ли класть `sdk.mjs` без бинарника в `.dmg` и AppImage Apache-2.0-проекта, из текста не следует; юридический вопрос, не проверено.

Рантайм:

| Вариант | Размер | Вывод |
|---|---|---|
| npm по умолчанию | 388 МБ (бинарник 320 МБ) | нет |
| npm `--omit=optional` | 67 МБ `node_modules`, из них `sdk.mjs` 1,3 МБ; читает без бинарника | нужен Node на машине пользователя или свой в пакете |
| PyPI | 306 МБ колесо; зависимости `anyio`, `jsonschema`, `mcp` | нужен Python на машине пользователя |
| читать JSONL самим в C++ в `roostd` | 0 | отвергнут: формат внутренний (ADR 015) |

Node и Python на машине пользователя не гарантированы, а свой рантайм в пакете — десятки МБ и лицензия SDK под вопросом. Чтение файла — это разбор строк JSON и склейка по `parentUuid`, `QJsonDocument` его делает без новых зависимостей (docs/design/10-licenses.md: новая зависимость только по согласованию).

Решение для M10 — ADR 015 §3: читать методом `_session/read` адаптера `claude-agent-acp` из самостоятельного архива (§6.10). `getSessionMessages` отвергнут: после сжатия контекста он отдаёт только хвост. Там же отвергнутые варианты из этой таблицы с причинами.

Не у каждой версии Claude Code есть свой SDK: у 2.1.342–2.1.344 SDK нет, а у 2.1.341 и 2.1.345 есть. Пакет 0.3.325: `engines.node` `>=18.14.0`, `exports["."]` — `{types: ./sdk.d.ts, default: ./sdk.mjs}`, `"type": "module"`, обязательных зависимостей нет, а бинарники платформ лежат в `optionalDependencies`.

---

## 5. Стек UI

### 5.1 Qt Quick: потоки

«The threaded renderer is currently used by default on Windows with Direct3D 11 …, Linux excluding Mesa llvmpipe, macOS with Metal, mobile platforms, … and with Vulkan regardless of the platform» (https://doc.qt.io/qt-6/qtquick-visualcanvas-scenegraph.html). Пока поток рендера рисует, GUI-поток свободен для событий и анимаций. JavaScript QML выполняется в GUI-потоке.

Платформа `offscreen`, на которой идут тесты в CI, не объявляет `RhiBasedRendering` (`src/plugins/platforms/offscreen/qoffscreenintegration.cpp:358`, qtbase `d8133df`), и Qt Quick тогда выбирает программный бэкенд `software` (`src/quick/scenegraph/qsgcontextplugin.cpp:117-119`, qtdeclarative `aa3b2a9`). У программного бэкенда поток рендера включается только переменной `QSG_RENDER_LOOP=threaded` (`src/quick/scenegraph/adaptations/software/qsgsoftwareadaptation.cpp:40-50`). Вывод: без этой переменной тест кадра на `offscreen` мерит GUI-поток вместе с рендером, а гонки между ними не возникают вовсе.

### 5.2 Qt: лицензии

Только под GPLv3: «Qt Canvas Painter, Qt CoAP, Qt Graphs, Qt GRPC, Qt HTTP Server, Qt Lottie Animation, Qt MQTT, Qt Network Authorization, Qt Qml Compiler, Qt Quick 3D, Qt Quick 3D Physics, Qt Quick Timeline, Qt Virtual Keyboard, Qt Wayland Compositor» (https://doc.qt.io/qt-6/licensing.html). Остальное, включая Core, Gui, Qml и Quick, — LGPLv3. Что именно входит в Qt Qml Compiler и касается ли это `qmlcachegen`, на странице не сказано.

### 5.3 xterm.js и Electron

- Разбор и рендер в главном потоке renderer'а; вынос в worker закрыт как непрактичный: «multiple terminals in one page will slow down each other» (https://github.com/xtermjs/xterm.js/issues/3368).
- Вывод обрабатывается порциями короче кадра (16 мс), пропускная способность «5 - 35 MB/s» (https://xtermjs.org/docs/guides/flowcontrol/).
- Около 16 WebGL-контекстов на страницу, сверх лимита гаснет самый старый терминал (https://github.com/xtermjs/xterm.js/issues/6068).
- Мейнтейнер: парсер «hit some hard limits around what's possible in JS», изучают переход на libghostty (https://github.com/xtermjs/xterm.js/issues/5686).
- Задержка нажатия: на macOS первоисточника с цифрами для xterm.js нет. Linux, 2024, Typometer, среднее: xterm 5,3 мс, alacritty 6,9 мс, Hyper (Electron + xterm.js) 39,8 мс (https://beuke.org/terminal-latency/).

### 5.4 Прочие фреймворки

| Фреймворк | Что выяснено | Источник |
|---|---|---|
| Tauri | на Linux системный WebKitGTK с известными проблемами графики; WebGL-рендер xterm.js под ним | https://v2.tauri.app/develop/debug/linux-graphics/; https://github.com/xtermjs/xterm.js/issues/5847 |
| GPUI | gpui 0.2.2 (2026-10-30), API до 1.0; у расширений Zed нет своих панелей | crates.io; https://github.com/zed-industries/zed/issues/18496 |
| Dear ImGui | v1.93.0 (2026-10-14); простоя без ввода из коробки нет (https://github.com/ocornut/imgui/issues/9444); HarfBuzz нет (#9518); ImHex отказывается грузить плагин чужой версии | https://github.com/WerWolv/ImHex/blob/master/lib/libimhex/source/api/plugin_manager.cpp |
| Slint | лицензия без отчислений «does not permit the distribution of Application that exposes the APIs» | https://github.com/slint-ui/slint/blob/master/LICENSES/LicenseRef-Slint-Royalty-free-2.0.md |
| RmlUi | на Wayland без буфера обмена, HiDPI и IME, на X11 без HiDPI и IME; полноценно через SDL | README https://github.com/mikke89/RmlUi |
| egui, iced | терминальные виджеты на `alacritty_terminal` есть, UI плагинов на лету нет | README egui_term, iced_term |

Размер релиза под macOS arm64 по GitHub Releases: Tracy (ImGui) — 25 МБ zip, ImHex (ImGui) — 45 МБ dmg, runner (GPUI) — 44 МБ dmg, Nheko (Qt Quick) — 69 МБ dmg, Wave (Electron) — 190 МБ dmg. Отсюда оценка «Qt добавляет 25–45 МБ» в design.md: это разница между приложениями разного объёма, а не замер одного приложения на двух стеках.

---

## 6. Как чужие чаты подключают Claude Code (обзор 2026-12-12)

Вопрос: как редакторы и GUI с чатом говорят с Claude Code, и умеет ли кто-то показывать чатом сессию, которую ведёт другой процесс — у roost это `claude --bg` под супервизором Claude. Версии — в таблице в начале документа. Код читался в клонах; VS Code — по распакованному VSIX; JetBrains-плагин, Warp и Conductor — только по документации (ZIP плагина отдаёт HTTP 451, сайт Conductor — 403, о Conductor ничего не утверждается). Claude-сессий при обзоре не запускали.

### 6.1 Что даёт сам Claude Code

- `-p --output-format stream-json [--input-format stream-json] [--include-partial-messages]` — поток событий своего процесса, с токенами при `--include-partial-messages`; `--permission-prompt-tool` отдаёт запросы разрешений MCP-инструменту (https://code.claude.com/docs/en/cli-reference.md). Agent SDK — обёртка над тем же: `query()` запускает `claude` с этими флагами.
- Запущенную `--bg` сессию так не продолжить. `claude --resume <id> "prompt"` из терминала отправляет prompt в фоновую сессию и делает `attach`; с перенаправленным вводом-выводом, с флагами, которые читают вывод (`--output-format json`), или с флагами настройки сессии Claude Code «sends nothing and exits with status 1». `--fork-session` продолжает копию, а не саму сессию (https://code.claude.com/docs/en/sessions.md, «Resume a running background session»). Отсюда вывод, не прогон: SDK `query({resume})` и `-p --resume … --output-format stream-json` на живой `--bg` сессии отказывают.
- Два писателя портят сессию: «If you resume the same session in two terminals or two `claude -p` runs at the same time, both write to one transcript. When you resume that session later, messages from one of them can be missing» (там же, «Branch a session»).
- Из оболочки в фоновую сессию пишет только `claude attach` (и `--resume` с prompt, который сам кончается `attach`). Панель peek в agent view отвечает без attach, но на запрос разрешения так ответить нельзя: «replying doesn't answer it. To answer the dialog, attach» (https://code.claude.com/docs/en/agent-view.md, «Peek and reply»). Протокол супервизора не документирован, а файлы `~/.claude/jobs/<id>/` «are not a stable interface» (там же).
- Состояние снаружи: «`claude agents --json` is the supported way to read session state from outside Claude Code»; при `status: waiting` есть поле `waitingFor`: `permission prompt`, `input needed`, `sandbox request`, `worker request`, `dialog open` (там же, «List sessions as JSON»). В §4.1 поля не нашли, потому что ни одна сессия в тот момент не ждала. На 2026-12-12 в листинге тоже нет ни одной ждущей: у сессий `blocked` процесс завершён, `status` пуст.
- Хук `PermissionRequest` может ответить сам: `hookSpecificOutput.decision.behavior` `allow` или `deny`, плюс `updatedInput`, `updatedPermissions`. При хосте SDK или `--permission-prompt-tool` «the hooks run alongside your host, and whichever decides first applies» (https://code.claude.com/docs/en/hooks.md, «PermissionRequest»). Как хук уживается с диалогом в TUI (видно ли диалог, пока хук ждёт), не описано; проба на 2.1.346: пока хук держит запрос, диалог TUI виден, а листинг показывает ожидание (§6.10). `Notification` с `permission_prompt` приходит только через ~6 с ожидания (там же).
- Remote Control идёт через API Anthropic, только с подпиской, и локального клиентского API не имеет (https://code.claude.com/docs/en/remote-control.md). Для roost не годится.
- Условия: продукты на Agent SDK «should use API key authentication»; «Anthropic does not permit third-party developers to … route requests through Free, Pro, Max, or Ultra plan credentials on behalf of their users». Пользователю не запрещено входить своей подпиской в немодифицированный бинарник Claude Code (https://code.claude.com/docs/en/legal-and-compliance.md, «Authentication and credential use»). Чтение транскрипта запросов к API не делает. Ввод в `claude attach` пользователя идёт через его же бинарник и его же вход. Отправка prompt через SDK от имени подписчика, по нашему прочтению, под это ограничение попадает; граница неоднозначна, и README claude-code-viewer так её и называет. claude-code-viewer из-за этого сделал отправку через SDK опциональной, а чтение оставил всегда включённым (`README.md:12-20`).

### 6.2 Zed и claude-agent-acp

Адаптер `@agentclientprotocol/claude-agent-acp` (бывший `zed-industries/claude-code-acp`) — ACP-агент поверх Agent SDK. Код Apache-2.0 (`package.json:66`), зависимость `@anthropic-ai/claude-agent-sdk` 0.3.341 (`package.json:72`), Node ≥ 22 (`package.json:68`). В реестре ACP он записан с авторами «Anthropic, Zed Industries, JetBrains» и лицензией `proprietary`: архивы несут бинарник `claude` (https://cdn.agentclientprotocol.com/registry/v1/latest/registry.json).

- Транспорт: ACP по stdio. Живая сессия — SDK `query()` с `includePartialMessages: true` (`src/v1/acp-agent.ts:11080`), разрешения — `canUseTool` → `session/request_permission` (`src/v1/acp-agent.ts:9776`, `:11088`). v2 тоже стоит на `query()` (`src/v2/agent.ts:1541`).
- Чужая живая сессия: адаптер её не ведёт. Перед `session/load` и `resume` он читает реестр живых процессов `~/.claude/sessions/<pid>.json` («The format is not documented», `src/session-index/live-registry.ts:1-6`) и отказывает с `-32600`, `reason: thread_active_writer`: «This Claude session is in use by another Claude Code process» (`src/v1/session-writers.ts:32`, `:162-196`).
- Чтение: `_session/read`. Это расширение адаптера (имя с `_` — свой метод по `docs/protocol/v1/extensibility.mdx:47` спецификации), а не метод ACP. «An ACP v1 or v2 client can poll `_session/read` while a terminal continues a Claude conversation. The adapter reads the transcript and its recorded subagents from disk» (`docs/session-read.md:3`). Ответ — обычные `session/update` (`user_message_chunk`, `agent_message_chunk`, `agent_thought_chunk`, `tool_call`, `tool_call_update`, `plan`), плюс курсор. Повторное чтение с курсором отдаёт только хвост. Неизменённая сессия проверяется по identity, размеру и времени файла без разбора. Сессия с вызовами Agent/Task разбирается целиком на каждом опросе (`docs/session-read.md:7-9`, `:17`).
- Как читает: сырой JSONL сам (`src/resumed-session.ts:347`), склейку цепочки по `parentUuid` отдаёт `getSessionMessages` через `sessionStore` (`src/session-read.ts:481-529`). Сверх SDK: история до сжатия контекста — «Claude Code writes each `compact_boundary` with `parentUuid: null`, so after a compaction the chain starts at its summary» (`src/resumed-session.ts:84-86`), ветки ответов, точка `rewind.json`, транскрипты подагентов, заголовок.
- Чего в файле нет: «A permission or input request of a child is not in any file» (`docs/session-read.md:100`). Для корня, по устройству файла, ожидающий вызов виден только как `tool_call` без `tool_call_update`: так выглядит любой вызов без результата (§6.10). Ожидание разрешения на живой сессии не замерялось.
- Рантайм: npm-пакет или самостоятельные архивы под Linux, macOS и Windows. Архив — исполняемый файл, собранный `bun build --compile`, и рядом бинарник `claude` из `@anthropic-ai/claude-agent-sdk-<платформа>` (`scripts/build-binary.mjs:51`, `:103-105`). Node не нужен. `CLAUDE_CODE_EXECUTABLE` подменяет `claude` на установленный пользователем, не ниже 2.1.328 (`README.md:41-53`). Архив darwin-arm64 0.117.1 — 184,5 МБ (`Content-Length` релиза).
- Zed: агенты ставятся из реестра ACP (`REGISTRY_URL`, `crates/project/src/agent_registry_store.rs:20`). Если есть архив под платформу, берётся он, иначе `npx` (`agent_registry_store.rs:445-455`). Архив качается во время работы и сверяется по `sha256`, в пакете Zed его нет. Для Claude Zed обнуляет `ANTHROPIC_API_KEY` (`crates/agent_servers/src/custom.rs:236-238`), обновление — по свежести реестра. `_session/read` Zed не вызывает (grep по `crates/` пуст): история берётся через `session/list`, `session/load` и `session/resume` (`crates/agent_servers/src/acp/v1.rs:1586-1677`).

### 6.3 JetBrains

- Плагин «Claude Code [Beta]» (Anthropic, 0.1.14-beta от 2025-12-05) запускает `claude` во встроенном терминале и подключает его к MCP-серверу IDE по `ws://` на loopback с токеном. «It does not bundle its own copy of the CLI» (https://code.claude.com/docs/en/jetbrains.md). Чата нет. Содержимое ZIP не проверено (HTTP 451).
- ACP-агенты в AI Assistant ставятся из реестра ACP. «The IDE automatically downloads and manages a Node.js or Python runtime if required» (https://www.jetbrains.com/help/ai-assistant/acp.html). Главный клиент адаптера — JetBrains AIR. Для него в адаптере есть индекс сессий (страницы, порядок, подписка на список), `_session/read` по курсору и расширения разрешений (`docs/air-extensions.md:1643-1700`). Использует ли AIR `_session/read` для сессий из терминала, по коду AIR не проверено: код закрыт.

### 6.4 VS Code (официальное расширение)

- Лицензия: «© Anthropic PBC. All rights reserved» (`extension/package.json`). Внутри `extension/resources/native-binary/claude` (309 МБ в сборке win32-x64), SDK вкомпилирован в `extension.js`. Расширение запускает свой `claude` той же версии (2.1.346), а не установленный у пользователя. Подменить его можно настройкой `claudeCode.claudeProcessWrapper` (https://code.claude.com/docs/en/vs-code-settings.md).
- Чат: свой дочерний `claude` на вкладку, `["--output-format","stream-json","--verbose","--input-format","stream-json"]` (строка в `extension.js`), плюс `--resume`, `--fork-session`, `--permission-prompt-tool`. Разрешения — `can_use_tool` по stdio. Терминальный `claude` подключается к MCP-серверу `ide` расширения по WebSocket, через lock-файл `<port>.lock` с токеном.
- История общая с CLI: расширение читает `~/.claude/projects/**/<id>.jsonl` само. Чужую сессию оно открывает новым процессом с `--resume`, к работающему не подключается («start a task in one and continue it in the other», https://code.claude.com/docs/en/vs-code-settings.md). Реестр `~/.claude/sessions/<pid>.json` с видами `interactive`, `bg`, `daemon`, `daemon-worker` оно разбирает (`var e2t=["interactive","bg","daemon","daemon-worker"]` в `extension.js`). Что с ним делает интерфейс, не проверено. Живое слежение за файлом, который пишет другой процесс, не найдено. Сборки для macOS и Linux не смотрелись.

### 6.5 Neovim

- claudecode.nvim (MIT): Neovim — MCP-сервер IDE по WebSocket, `claude` — TUI в терминале Neovim. Lock-файл `~/.claude/ide/<port>.lock` с `authToken` (`lua/claudecode/lockfile.lua:130-134`). Разрешения на правки — блокирующий MCP-инструмент `openDiff` (`lua/claudecode/tools/open_diff.lua:104`). Историю не читает.
- avante.nvim (Apache-2.0): ACP, команда `claude-agent-acp` с `ACP_PERMISSION_MODE=bypassPermissions` по умолчанию (`lua/avante/config.lua:428-435`). История через `session/load`. Перед загрузкой запускается свежий процесс агента, потому что некоторые агенты «keep a stale copy of a session that was continued elsewhere» (`lua/avante/acp_session_selector.lua:142-143`).
- codecompanion.nvim (Apache-2.0): ACP с `claude-agent-acp`, адаптер пользователь ставит сам (`doc/configuration/adapters-acp.md:403-404`). Второй путь — TUI в терминальном буфере, состояние которого приходит из хуков `Notification`, `PermissionRequest`, `PostToolUse`, `Stop`, `UserPromptSubmit`, установленных в `~/.claude/settings.json` (`lua/codecompanion/interactions/cli/integrations/claude.lua:12-18`).

### 6.6 Emacs

- agent-shell на acp.el (GPL-3.0): ACP, `claude-agent-acp` из `npm -g` (`agent-shell-anthropic.el:110-114`). Обновление — `npm install -g …@latest`, затем `claude update` (`agent-shell-anthropic.el:118-126`). Сессии восстанавливает лесенкой: `session/resume` без повтора истории, иначе `session/load` с повтором (`agent-shell.el:1058-1076`). `session/update` после конца хода считает ошибкой (`agent-shell.el:3232-3246`), то есть чужие живые обновления не ждёт.
- claude-code-ide.el (GPL-3.0): MCP-сервер IDE и `claude` в vterm или eat; `openDiff` — в ediff (`claude-code-ide-mcp-handlers.el:352-367`).
- claude-code.el (Apache-2.0): только TUI. Ответы на запросы — клавиши `1`, `2`, `3` и Enter, которые пакет шлёт в терминал (`claude-code.el:432-436`), события — из хуков через `emacsclient` (`bin/claude-code-hook-wrapper`).

### 6.7 Warp

Warp запускает настоящий `claude` в своём терминале. Плагин Claude Code `warp@claude-code-warp` ставит хуки (`SessionStart`, `Stop`, `Notification`, `PermissionRequest`, `UserPromptSubmit`, `PostToolUse`, `StopFailure`). Скрипты хуков шлют JSON в OSC 777 прямо в поток PTY, поэтому это работает и по ssh. Версия протокола согласуется как минимум из версий плагина и Warp. На разрешение Warp не отвечает, только уведомляет. Истории нет: «Claude Code sessions do not appear in the Conversation Panel» (https://docs.warp.dev/agents/cli-agents/claude-code/). Код Warp закрыт, плагин — MIT (https://github.com/warpdotdev/claude-code-warp).

### 6.8 GUI-обёртки

- opcode (AGPL-3.0): `claude -p … --output-format stream-json --verbose --dangerously-skip-permissions`, процесс на каждый prompt (`src-tauri/src/commands/claude.rs:1244-1248`). История — свой разбор JSONL (`claude.rs:1186-1218`), без слежения.
- crystal (MIT, заброшен в пользу Nimbalyst): `claude` в node-pty, но в режиме stream-json, без TUI. Разрешения — MCP-сервер через `--permission-prompt-tool mcp__crystal-permissions__approve_permission` (`main/src/services/panels/claude/claudeCodeManager.ts:139-147`). В сборке лежит `@anthropic-ai/claude-code` с лицензией «All rights reserved» (`NOTICES:3816-3821`).
- claudecodeui (AGPL-3.0): SDK `query()` с `resume` и `canUseTool` (`server/modules/providers/list/claude/claude-runtime.provider.ts:458-459`, `:1442`). Свой разбор JSONL, включая `compact_boundary`, `queue-operation` и уведомления фоновых подагентов. chokidar с опросом раз в 6 с по `~/.claude/projects` обновляет список сессий (`server/modules/providers/services/sessions-watcher.service.ts:12-43`). Перечитывает ли открытый чат файл, который пишет другой процесс, не проверено. Второго писателя не обнаруживает.
- claude-code-viewer (MIT): единственный из просмотренных клиентов с готовым интерфейсом для чужой живой сессии. Рекурсивный `fs.watch` по `~/.claude/projects` (`src/server/core/events/services/fileWatcher.ts:126`), дребезг 100 мс на файл, SSE-событие, клиент перечитывает сессию целиком. Свой разбор с Zod, а непонятная строка становится записью `x-error`, а не теряется (`src/server/core/claude-code/functions/parseJsonl.ts`). Отправка через SDK с `pathToClaudeCodeExecutable` установленного `claude` (`src/server/core/claude-code/models/ClaudeCode.ts:187`) — опциональна, см. §6.1.
- happy-cli (MIT): сам запускает `claude` — TUI в терминале пользователя или свою реализацию SDK со stream-json и `--permission-prompt-tool stdio` (`src/claude/sdk/query.ts:287-297`). JSONL своей сессии пересылает на телефон через `fs.watch` плюс опрос раз в 3 с.

### 6.9 Сравнение

«Чужая живая» — показывает ли сессию, которую сейчас пишет другой процесс.

| Продукт | Транспорт | Чужая живая | Поток | Разрешения | Рантайм и `claude` |
|---|---|---|---|---|---|
| claude-agent-acp | SDK + ACP stdio | только `_session/read` | токены; при чтении целые записи | `canUseTool` → ACP | Node 22 или архив 184 МБ со своим `claude` |
| Zed | ACP | нет | токены | ACP | архив из реестра, иначе `npx` |
| JetBrains AI | ACP | не проверено | токены | ACP | IDE ставит Node сама |
| JetBrains-плагин | TUI + MCP IDE | — | экран | TUI | `claude` пользователя |
| VS Code | SDK, stream-json | не найдено (`--resume` новым процессом) | токены | `can_use_tool` | свой `claude` 309 МБ |
| claudecode.nvim, claude-code-ide.el | TUI + MCP IDE | — | экран | TUI, `openDiff` | `claude` пользователя |
| avante, codecompanion, agent-shell | ACP | нет | токены | ACP | адаптер ставит пользователь |
| claude-code.el, Warp | TUI + хуки | — | экран | клавиши в TUI / только уведомление | `claude` пользователя |
| opcode, crystal | stream-json | нет | сообщения | обход / MCP-инструмент | `claude` пользователя |
| claudecodeui | SDK | список, чат не проверен | сообщения | `canUseTool` | Node, SDK |
| claude-code-viewer | JSONL + SDK | да | сообщения | `canUseTool` (опц.) | Node, SDK |

Ни один продукт не использует `claude --bg`, `claude agents --json` и `claude attach`: в клонах grep по ним пуст, в VSIX их тоже нет. О живых чужих процессах знают только адаптер и VS Code, через недокументированный реестр `~/.claude/sessions/<pid>.json`. Бинарник Claude или Agent SDK несут архивы адаптера, расширение VS Code и сборка crystal (`NOTICES`). Zed и JetBrains AI качают адаптер из реестра во время работы. Остальные берут `claude` пользователя или ставят адаптер с npm при пользователе.

### 6.10 Замер `_session/read`

`@agentclientprotocol/claude-agent-acp@0.117.1` поставлен `npm install --omit=optional --ignore-scripts` в каталог для опытов: 79 МБ `node_modules`, из них адаптер 4,8 МБ и SDK 5,0 МБ. `CLAUDE_CODE_EXECUTABLE` указывал на несуществующий файл, ACP v1 с `clientCapabilities.session.cursors`. Claude-сессий не запускалось. Сам адаптер при `initialize` пытается запустить `claude auth status` (в stderr: `claude auth status failed: spawn /nonexistent/claude ENOENT`), но чтению это не мешает. Node v26.14.0, macOS arm64, Claude Code 2.1.325.

| Транскрипт | Чтение с начала | Повтор по курсору без изменений |
|---|---|---|
| 1,3 МБ, 146 сообщений | 28 мс, 122 обновления | 7–8 мс, 0 обновлений, тот же курсор |
| 35 МБ, с вызовами Agent | 464–485 мс, 3995 обновлений | 238–269 мс, 0 обновлений |
| 92 МБ, 57 записей `compact_boundary`, 200 вызовов Agent/Task | 965 мс, 6151 обновление | 433–460 мс, 0 обновлений |

- Слежение: копия транскрипта 1,3 МБ в отдельном `CLAUDE_CONFIG_DIR`. Первая половина строк — чтение с начала (64 обновления), затем четыре дозаписи по ~47 строк, после каждой чтение по курсору: 6–15 мс, по 9–19 новых обновлений, без `invalid_cursor`. После одной из дозаписей `tool_call` на один больше, чем `tool_call_update`: вызов без результата приходит отдельным `tool_call`, и результат догоняет его следующим чтением.
- Повтор без изменений дёшев (7–8 мс) только у сессии без вызовов Agent, Task и ExitPlanMode. С ними адаптер на каждом опросе разбирает историю заново (`docs/session-read.md:17`), отсюда 0,25–0,45 с на 35 и 92 МБ.
- Сжатие контекста: на транскрипте 92 МБ `getSessionMessages` (SDK 0.3.341) вернул 113 сообщений, из них 7 пользовательских с текстом, и первое начинается с «This session is being continued from a previous conversation that ran out of context». Адаптер на том же файле отдал 219 `user_message_chunk`, то есть и историю до сжатий. Поэтому первая редакция ADR 015 §3 с голым `getSessionMessages` отвергнута.
- Скрипты опыта — вне репозитория (`read.mjs`, `live.mjs`, `compact.mjs` в каталоге задачи), в CI не входят.

Архив из реестра ACP (`claude-acp` 0.117.1, `claude-agent-acp-darwin-arm64.zip`), тот же сценарий. `sha256` скачанного через `curl` файла совпал с реестром (`58480d5a…6f2ce0`), атрибута карантина нет (только `com.apple.provenance`). PATH ребёнка — `/usr/bin:/bin`, `node`, `bun` и `npm` на нём не находятся. Транскрипты те же файлы; средний (35 МБ) за время между замерами подрос, поэтому npm-адаптер прогнан заново, в тот же час:

| Транскрипт | npm: чтение / повтор | Архив: чтение / повтор | Обновления у обоих |
|---|---|---|---|
| 1,3 МБ | 22 мс / 0–1 мс | 19 мс / 0–1 мс | 122, `user_message_chunk` 6 |
| 32,7 МБ | 260 мс / 111–113 мс | 177 мс / 72–73 мс | 364, `user_message_chunk` 26 |
| 37,3 МБ (живая сессия, была 35 МБ) | 447 мс / 182–196 мс | 326 мс / 124–126 мс | 4156, `user_message_chunk` 117 |
| 92 МБ, 57 `compact_boundary` | 885 мс / 379–384 мс | 646 мс / 268 мс | 6151, `user_message_chunk` 219 |

- Число обновлений по видам на всех четырёх файлах совпало с npm. 219 `user_message_chunk` на сжатом 92 МБ подтверждено. Курсор после повтора тот же, `invalid_cursor` не было. Сравнивались счётчики по видам, а не содержимое обновлений.
- Слежение (`live.mjs`, копия 1,3 МБ, четыре дозаписи): чтение по курсору 5–9 мс, 13–21 обновление, как у npm (6–15 мс, 9–19).
- `initialize`: 91–92 мс на втором и последующих запусках против 166–168 у npm; 795 мс на первом запуске архива (холодный запуск, повтор не снимался). Адаптер так же пишет `claude auth status failed: ENOENT … /nonexistent/claude` в stderr.
- Размер: zip 184 510 405 байт, распаковано 404 МБ (`du`): два Mach-O arm64 — `claude-agent-acp` 92,8 МБ (ad-hoc подпись linker-signed, без `TeamIdentifier`, идентификатор `a.out`) и `claude` 313,7 МБ (подпись Developer ID, `TeamIdentifier=Q6L2SF6YDW`, `com.anthropic.claude-code`, в строках версия 2.1.341). `claude` не запускался; используется ли он адаптером по умолчанию, не проверено. Для чтения он не нужен: `claude-agent-acp`, скопированный один в пустой каталог, на 92 МБ отдал те же 6151 обновление и 219 `user_message_chunk` (чтение 672 мс, повтор 267–273 мс), так что после распаковки достаточно хранить 92,8 МБ.
- Рантайм: в `claude-agent-acp` зашит Bun v1.4.5 (`strings`: `Bun v1.4.5`, `bun-v1.4.5`); версию Node внутри обнаружить не удалось.
- Не проверено: другие платформы архива (Linux, x64), Gatekeeper при запуске из скачанного через браузер или `Quarantine`-файла (ad-hoc подпись без нотаризации), отличие содержимого обновлений. Работа с живым `claude` снята ручным прогоном ниже.

Ручной прогон с живым `claude` 2.1.346 и тем же адаптером 0.117.1 (#374, шаг 6): `roostd` и бэкенд из trunk в отдельных `ROOST_CONFIG`, `ROOST_SOCKET`, `ROOST_DATA`, одноразовая `claude --bg --model haiku`, управление командами `claude.chat.*`.

- Согласие и установка: первый `claude.chat.open` даёт `runtime {state: consent, downloadBytes: 184510405}`; после `setup {allow: true}` `installing` сменился `ready` за около 36 с. В `ROOST_DATA` лежит только `claude-acp/0.117.1/{claude-agent-acp, installed.json}`, 89 МБ; вложенный `claude` не хранится, `installed.json` — `sha256` архива и версия.
- Gatekeeper: у бинаря нет `com.apple.quarantine` (только `com.apple.provenance`), подпись ad-hoc; адаптер стартует из каталога данных без вопроса системы. Скачивание через браузер по-прежнему не проверено.
- Чтение: `open` отдаёт снимок, запись в транскрипт приходит событиями `items` и `status`; `claude.chat.send` вставляет текст в attach PTY, ответ приходит в чат. `claude.chat.interrupt` посреди хода даёт частичный ответ и `notice` `Interrupted` (сырое обновление — `user_message_chunk` `[Request interrupted by user]`).
- Вопрос: при `AskUserQuestion` листинг даёт `state: blocked, status: waiting, waitingFor: "input needed"`, чат — `status` `blocked` с тем же `detail`; `send` отвечает «session is blocked; continue in the terminal», `interrupt` — «nothing to interrupt». Вызова в этот момент в транскрипте нет, он появляется после ответа. Esc из терминала снимает вопрос: `tool_call` `kind: other` (`_meta.claudeCode.toolName: AskUserQuestion`), `tool_call_update` `failed` и `user_message_chunk` `[Request interrupted by user for tool use]`.
- `--bg` сессия шла в auto mode: команда `Bash` вне каталога выполнилась без вопроса, так что ожидание разрешения не воспроизведено, а `waitingFor` в этом режиме даёт вопрос. Ожидание разрешения снято отдельной пробой 2026-12-22 (#983), 2.1.346, `--permission-mode default`, команда `Bash`: `state: blocked`, `status: waiting`, `waitingFor: "permission prompt"`, и без ответа хука `PermissionRequest`, и пока хук держит запрос; диалог TUI виден в обоих случаях (`tests/fixtures/claude_agents_waiting.json`).
- `Agent` асинхронный: `tool_call` `kind: think`, `toolName: Agent`, вывод `Async agent launched successfully…`; шагов подагента в `_session/read` нет, после конца подагента главная сессия отвечает обычным `agent_message_chunk`; запись `task-notification` (`type: user`, `origin.kind: task-notification`, XML) адаптер отбрасывает, `user_message_chunk` из неё нет (синтетика `agent_async`).
- Другие обновления живого потока: `cursor_update` (`before:<uuid>` с `anchor {type: user_message}` и `capabilities {fork}`, в конце `read:v1:…`) и `session_info_update {title}`. У `haiku` блоков `thinking` не было.
- После Esc на вопросе `claude agents --json` отдаёт `state: working` при `status: idle`, и так до следующего хода. При этом сессия стоит у пустого приглашения. Замер на claude 2.1.346 (haiku, опрос раз в 2 с):
  - После Esc на вопросе строка 500 с держалась `working` и `idle`, в `~/.claude/jobs/<id>/state.json` было `tempo: idle` и `inFlight.tasks: 0`.
  - Ход кончился, а фоновый подагент (`Agent` с `ping -c 90`) ещё работал. Все 100 с строка была `working` и `busy`, в `state.json` было `inFlight.kinds: [local_agent]`. После конца подагента — `done` и `idle`.
  - Вывод: подагент не даёт `working` и `idle`. Поэтому адаптер roost читает `working` при `idle` как `idle` (`plugins/claude/backend/agents.cpp`).
  - Фоновый `Bash` (`run_in_background`, `ping -c 90`) после конца хода: строка `done` + `busy`, а адаптер уже читает эту пару как `working`. В `state.json` было `inFlight.kinds: [local_bash]`. После конца задачи строка стала `done` + `idle`.
  - `Monitor` не замерялся.
- Первое чтение большого транскрипта (адаптер напрямую: `initialize` и `_session/read` с начала):

| Транскрипт | Обновлений | `initialize` | `_session/read` | Пик RSS адаптера |
|---|---|---|---|---|
| 47 МБ | 5279 | 0,10 с | 0,48 с | 666 МБ |
| 130 МБ | 10497 | 0,11 с | 1,24 с | 1163 МБ |

- Память адаптера около 9–14 размеров файла: на 130 МБ больше 1 ГБ на время чтения. Время с большим запасом укладывается в таймаут 30 с. Память бэкенда roost не мерилась: большой транскрипт не от `--bg` сессии, через `claude.chat.open` его не открыть.
- Память после чтения адаптер отдаёт сам. Замер: открытый адаптер без новых запросов, RSS по `ps`, два прогона на 130 МБ. Сразу после ответа держит 1153–1229 МБ, через 15 с столько же, через 30 с уже 108–109 МБ, через 120 с 109 МБ (после `initialize` было 84 МБ). Поэтому ридер не перезапускает адаптер после больших чтений. Цена: около 30 с после первого чтения большого чата на машине держится лишний гигабайт.

- Картинка во вставке (`claude` 2.1.346, замер владельца, не наш скрипт: `claude` мы не запускали):
  - Вставка, в которой только путь к картинке, экранированный как в оболочке (`/a/red\ square.png`), превращается в TUI во вложение `[Image #1]`. В расшифровке тогда блок `image` с данными и текст `[Image: source: <путь>]`; инструмент не вызывается, разрешение не нужно.
  - Путь и текст в одной вставке (`/a/x.png What color?`) вложением не становятся: модель читает файл сама инструментом `Read`, а вне cwd в режиме по умолчанию это запрос разрешения.
  - ACP отдаёт эту запись двумя `user_message_chunk` одного `messageId`: `image` с `data` и `mimeType` без `uri` (фикстура `tests/fixtures/claude_acp/user_blocks.updates.ndjson`) и следующий текстовый `[Image: source: <путь>]`. Фикстура `user_image_source.updates.ndjson` собрана вручную по этому описанию (адаптер с таким транскриптом не гонялся), путь в ней подставляет тест.
  - Вывод: roost вставляет по одной вставке на путь, затем текст с Enter (07-agent-adapters.md, «Чат Claude»). Как `claude` читает экранирование, кроме пробела, не замерялось.

### 6.11 Что сделано правильно

- claude-agent-acp, `_session/read`: читатель без состояния с курсором, который переживает перезапуск читателя той же версии с теми же возможностями клиента (`docs/session-read.md:8`), и с дешёвой проверкой «ничего не изменилось». Ошибка `invalid_cursor` переводит клиента на чтение с начала. Эта схема ровно под «окно перечитывает по событию файла»: roost сохраняет курсор и идёт дальше без своего учёта позиции.
- claude-agent-acp, защита от второго писателя: прежде чем вести сессию, проверить, не пишет ли её живой процесс, и отказать с понятной причиной. Документация Claude Code прямо говорит, что два писателя теряют сообщения (§6.1).
- claude-agent-acp, сжатие и ветки: история через `compact_boundary.logicalParentUuid`, ветки ответов и `rewind.json` (`src/session-read.ts`, `src/resumed-session.ts`, `src/transcript-branches.ts`). Иначе это пришлось бы писать самим на внутреннем формате.
- Zed: адаптер не входит в пакет редактора. Архив качается из реестра во время работы, сверяется по `sha256` и обновляется вместе с реестром. Лицензия бинарника Claude так остаётся вопросом его владельцев, а не Zed.
- VS Code, claudecode.nvim, claude-code-ide.el: локальный IPC через lock-файл с правами 0600 и случайным токеном в заголовке. Токен нужен, потому что слушатель на 127.0.0.1 доступен любому локальному процессу (README claude-code-ide.el, раздел о безопасности).
- Warp, codecompanion, claude-code.el: хуки как поток событий из TUI без разбора экрана. Warp ещё и согласует версию протокола и шлёт события через PTY, поэтому они переживают ssh.
- claude-code-viewer: строка, которую разбор не понял, становится видимой записью `x-error`, а не исчезает. Чтение отделено от отправки, поэтому без SDK-авторизации остаётся рабочим.
- avante: перед `session/load` запускает свежий процесс агента, чтобы не получить устаревшую копию сессии, которую продолжили в другом месте.

### 6.12 Рекомендация для roost

Рекомендация писалась к первой редакции ADR 015 (решение о нативном чате M10): §1 — общая схема элементов чата, §2 — команды и события между окном и бэкендом, склейка изменений файла за 100 мс; §3 — чтение через Agent SDK, который бэкенд `claude` ставил npm в каталог данных, и скрипт `chat-reader.mjs` на Node с `getSessionMessages`; §4 — ввод вставкой и клавишами через attach PTY, который держит `roostd`. Принятое решение — гибрид ниже, но с архивом как единственным путём установки, а не npm: ADR 015 §3.

Ни у кого нет готового пути «чат над запущенной `--bg` сессией». Ближе всех `_session/read` claude-agent-acp — читатель транскрипта под случай «терминал пишет, клиент опрашивает»; в реестре ACP авторы адаптера — Anthropic, Zed Industries, JetBrains. Документированного канала записи в запущенную `--bg` сессию, кроме `claude attach`, нет (§6.1), поэтому §4 ADR 015 остаётся.

| Путь | Что даёт | Чем платим |
|---|---|---|
| Гибрид: чтение `_session/read`, ввод через attach PTY, ожидание по `waitingFor` из листинга | история через сжатия, подагенты, ветки; курсор; опрос без изменений за мс, если в сессии нет вызовов Agent, Task и ExitPlanMode; на выходе ACP `session/update`, по образцу которого ADR 015 §1 и строил элементы; Agent SDK не отправляет запросов от имени подписчика | Node ≥ 22 и npm, ~79 МБ, или архив 184 МБ без Node; `_session/read` — расширение адаптера, не метод ACP; адаптер при старте запускает `claude auth status`, а `CLAUDE_CODE_EXECUTABLE` требует `claude` ≥ 2.1.328; опрос сессии с Agent-вызовами — 0,25–0,45 с на 35–92 МБ |
| Первая редакция ADR 015 (отвергнута): `getSessionMessages` из своего `chat-reader.mjs` | меньше чужого кода, Node ≥ 18 | после сжатия видно только хвост (замер §6.10); подагенты, ветки, `rewind.json` — самим; свой JS-скрипт и подбор версии SDK под `claudeCodeVersion` |
| Свой разбор JSONL в C++ (решение §4.1 на trunk) | ни Node, ни SDK | формат внутренний; логику сжатия и веток повторять самим; ломается молча |
| `query({resume})` / `-p --resume` stream-json | токены, `canUseTool` | на запущенной `--bg` сессии по документации отказ с кодом 1 (§6.1; не прогонялось); `--fork-session` — копия; отправка через SDK от имени подписчика, по нашему прочтению, упирается в условия |
| ACP `session/load` / `resume` через адаптер | полный ACP, разрешения | адаптер сам отказывает (`thread_active_writer`), а без отказа это второй писатель |

Рекомендация — гибрид. В ADR 015 меняется только §3, плюс разбор в §1:

1. Пакет — `@agentclientprotocol/claude-agent-acp` вместо голого SDK, механика установки та же (npm в каталог данных, `--omit=optional --ignore-scripts`). Версия адаптера закрепляется в roost и поднимается после прогона на фикстурах и настоящем адаптере: курсоры другой версии адаптер не принимает, а `_session/read` может меняться между релизами. Что новый адаптер читает старые файлы, — довод ADR 015 §3, на адаптере не проверенный. `chat-reader.mjs` не нужен: бэкенд говорит с адаптером по ACP через stdio, один процесс на бэкенд. На событие файла — `_session/read` с сохранённым курсором, на `invalid_cursor` — чтение с начала и `reset`.
2. Разбор в C++ — ACP `session/update` вместо `SDKMessage`. Схема ACP публична и версионируется, у `tool_call` уже есть содержимое `diff {path, oldText, newText}`, которое ADR 015 §1 и взял за форму. Фикстуры снимаются с вывода `_session/read`.
3. Ожидание человека — по `waitingFor` из `claude agents --json`: поле документировано, в отличие от вывода «вызов без результата». На живой сессии оно ещё не наблюдалось, поэтому до проверки остаётся запасной признак `state: blocked`. Ответ — по-прежнему «Answer in terminal». Хук `PermissionRequest` — отдельное решение после проверки, как он уживается с диалогом TUI, и только с согласия пользователя: это правка его `settings.json`.
4. Архив из реестра (без Node, zip 184 МБ, распакованный 404 МБ с собственным `claude` 2.1.341, для чтения нужен только `claude-agent-acp` 92,8 МБ) — запасной путь для машин без Node, по образцу Zed: качать во время работы со сверкой `sha256`, в `.dmg` и AppImage не класть. На macOS arm64 по §6.10 он отдаёт те же счётчики обновлений, что npm, и читает на 27–32% быстрее; рекомендация не меняется.

Чего стоит: переписать ADR 015 §1 (таблица полей — по ACP) и §3 (установка, читатель); снять фикстуры заново; держать проверку на настоящем адаптере под `ROOST_REAL_CLAUDE=1` вне CI, потому что `_session/read` может поменяться с любым релизом адаптера. Плата за опрос на больших сессиях с подагентами — 0,25–0,45 с CPU на событие файла. Склейка событий за 100 мс из ADR 015 §2 её ограничивает, но ход с частой записью в транскрипт 90 МБ будет грузить ядро; на таком файле это не мерилось. Если `_session/read` исчезнет, запасной путь — `getSessionMessages` из SDK, который адаптер и так тянет, с той же потерей истории до сжатия.

Не проверено: как ожидание разрешения выглядит в транскрипте и в `waitingFor`; отказ SDK `query({resume})` на запущенной `--bg` сессии (вывод из документации); адаптер с `CLAUDE_CODE_EXECUTABLE` на настоящем `claude` (замер шёл без него, на Claude Code 2.1.325 ниже порога 2.1.328); поведение хука `PermissionRequest` рядом с диалогом TUI; ключи ответа в `claude attach`; Linux; закрытый код JetBrains-плагина, JetBrains AIR, Warp и Conductor; сборки VSIX под macOS и Linux.
