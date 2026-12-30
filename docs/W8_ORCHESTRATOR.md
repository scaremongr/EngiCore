# W8 · Передача следующему исполнителю

[Карточки, зависимости, критерии](GOAL_W8_PRODUCT_QUALITY.md) · [Фактический прогресс](parallel/W8.md)

## Стартовое поручение

> Продолжай W8 с W8-R1-01 по docs/GOAL_W8_PRODUCT_QUALITY.md. Сначала прочти AGENTS.md обоих репозиториев и docs/parallel/W8.md. Ветка AiCore w8/product-quality, VProject w8/vproject-quality. Проверь загруженные DLL, версии W7 и воспроизводимость исходного стенда. Затем докажи единый путь от политики и живого чата через AiDbWorker до отчёта. Работай только на тестовом стенде. Не трогай основные клоны, рабочие БД, профили, активные процессы и внешние сервисы. Фиксируй каждую проверенную карточку отдельным локальным коммитом. Обновляй журнал после этапа. При нехватке бюджета оставь команды, наблюдение, незавершённое и следующую карточку.

## Где взять ветки

На исходном компьютере использовать `C:\2_WORK\AiCore-w8` и `C:\2_WORK\vproject-w8`. Встроенный `vproject-w8\ai_core` — отдельное дерево AiCore на зафиксированном коде `9cdec409`. Документы следующего этапа находятся на вершине ветки AiCore. VProject `3e742d35` ссылается на этот код. Основной клон AiCore и старый `vproject\ai_core` не использовать для сборки W8.

Для передачи без push подготовлены два инкрементных Git bundle. Передать из `AiCore-w8\artifacts\qa\w8-transfer` в доверенный каталог на другой машине. Нужны имеющиеся клоны с базами AiCore `277267fe` и VProject `7fa5ec58`. Если базы отсутствуют, получить соответствующую историю штатным способом и снова проверить bundle. Ниже пример для новых каталогов и ещё не занятых веток. При наличии своих правок оставить их на месте и выбрать другие пути.

```powershell
$transfer = 'C:\handoff'
$ai = 'C:\2_WORK\AiCore'
$vp = 'C:\2_WORK\vproject'
git -C $ai bundle verify "$transfer\AiCore-W8.bundle"
git -C $vp bundle verify "$transfer\VProject-W8.bundle"
git -C $ai fetch "$transfer\AiCore-W8.bundle" refs/heads/w8/product-quality:refs/heads/w8/product-quality
git -C $vp fetch "$transfer\VProject-W8.bundle" refs/heads/w8/vproject-quality:refs/heads/w8/vproject-quality
git -C $ai worktree add C:/2_WORK/AiCore-w8 w8/product-quality
git -C $vp worktree add C:/2_WORK/vproject-w8 w8/vproject-quality
git -C $ai worktree add --detach C:/2_WORK/vproject-w8/ai_core 9cdec409
```

Сначала сверить `git rev-parse --show-toplevel`, `git status --short --branch`, `git log -1 --oneline`, `git worktree list` для двух репозиториев. В VProject выполнить `git ls-tree HEAD ai_core` и `git -C ai_core rev-parse HEAD`. Оба значения должны совпасть. Публикация требует отдельного решения, при публикации сначала сделать доступным код AiCore, потом gitlink хоста.

## Передача следующему исполнителю (актуально после R1–R4)

Все карточки `W8-R1-01` → `W8-R4-02` выполнены на стенде. Для решения владельца см. [W8_OWNER_DECISION.md](specs/W8_OWNER_DECISION.md) и [журнал](parallel/W8.md). Ограничение `environment == "test"` сохранено.

Новые команды проверки и эксплуатации:

```powershell
# Полный набор Python-проверок качества (вкл. test_w8_acceptance.py и PG12)
$env:PYTHONUTF8 = '1'
python -m unittest discover -s qa/quality -v

# Внешняя проверка здоровья сборщика (0 HEALTHY, 2 NO_ANSWERS, 1 ERROR/STOPPED)
python -m qa.quality.watch --check-health --out C:\QA\test01 --max-age-minutes 35

# Оценка независимого QA-агента на синтетическом корпусе (18 кейсов)
python -c "import json; from qa.quality.agent import evaluate_corpus; print(json.dumps(evaluate_corpus(), indent=2))"
```

Откат API без потери данных: применить `qa/quality/outcomes_disable_rollback.sql` (`vproject-w8/DATABASE/2026-12-30-w8-quality-outcomes-rollback.sql`). См. раздел 6 [W8_OWNER_DECISION.md](specs/W8_OWNER_DECISION.md).

## Как разделить работу

| Поток | Свои файлы и ответственность | Начало |
|---|---|---|
| Интегратор | Пара баз, gitlink, SDK, общий контракт, журнал, итоговые прогоны | R1-01 |
| Хост | `qt/AiLib`, политика, `AiDbWorker`, чат, контроль контекста | R1-02, затем R1-04 |
| Данные | `qa/quality/outcomes.sql`, миграции, роли, договор о полях | R1-03 параллельно R1-02 |
| Независимый QA | Тестовая БД, синтетические контрольные примеры, слепой прогон, логи | R1-02, R2-02 |
| Монитор и агент | `qa/quality/*.py`, веб-отчёт и связь с W7 | R2-01 → R2-03 → R3-01 → R3-03 |
| Интерфейс | `AiAdminDialog`, проверка ролей и пользовательских переходов | R3-02 параллельно R3-01 |

Один исполнитель проходит карточки последовательно. При параллельном запуске выделить отдельные рабочие деревья и порты, согласовать единственного владельца общего файла. Не запускать две сборки в одном дереве. Не передавать агентам весь репозиторий или огромные логи. На вход достаточно карточки, версий, релевантных файлов, агрегатов и выбранного примера. На выходе нужны SHA, команда, результат до и после, открытые риски и следующая задача.

## Воспроизведение

Windows, Qt 6.10.1 MSVC x64 с Pdf, Test и QPSQL, VS 2022, Python с psycopg2, PostgreSQL 12 и свободные локальные порты. CMake-проект должен быть сконфигурирован по AGENTS.md. Команды из AiCore-w8 для точечного прогона.

```powershell
cmake --build build_cmake --config Release --target AiCoreUiTests AiEngineer -- /m:3 /p:CL_MPCount=4
$env:PATH="C:\Qt\6.10.1\msvc2022_64\bin;$env:PATH"
$env:QT_QPA_PLATFORM='offscreen'
$env:QT_QPA_FONTDIR='C:\Windows\Fonts'
$env:AICORE_W8_SYNTHETIC_QTEST='1'
.\build_cmake\bin\Release\AiCoreUiTests.exe testW8RateSuccessfulAnswer testApp02ChatSessionPaneDefaultCoreRunnerAndTelemetryUi testChatPaneUxAttachCollapseStagingBusyAndFinalPreviewDedup -o build_cmake/w8ui-test.log,txt
$env:W8_SYNTHETIC_QTEST_LOG=(Resolve-Path build_cmake/w8ui-test.log).Path
python -m unittest discover -s qa/quality
```

При ненулевом коде команды остановить зависимые проверки. Тестовая строка `W8_FIXTURE` генерируется только для синтетического QTest. Без переменной журнала тест PostgreSQL использует встроенный пример. Не подставлять произвольные пользовательские логи.

Стенд VProject требует готовых Debug-зависимостей хоста, VProject.lib, Logger, GenWordDocLib, Qtitan, бинарников DWG и QPSQL. На исходной машине использованы копии вспомогательных бинарников из локальной сборки. В bundle они отсутствуют. Не запускать VProject.exe из пользовательской установки. В VS x64 Developer PowerShell с Qt и jom в PATH из `vproject-w8` выполнить по очереди. Проверить, что DLL обновлены именно в стенде.

```powershell
$targets = @('qt/AiCore/AiCore.pro','qt/AiCoreUi/AiCoreUi.pro','ai_core/src/core/AiCore.pro','ai_core/src/ui/AiCoreUi.pro','qt/AiLib/AiLib.pro')
foreach ($target in $targets) {
    Push-Location (Split-Path $target)
    try {
        qmake.exe (Split-Path $target -Leaf) -spec win32-msvc CONFIG+=debug CONFIG-=release
        if ($LASTEXITCODE) { throw $target }
        jom.exe -f Makefile.Debug -j 6
        if ($LASTEXITCODE) { throw $target }
    } finally { Pop-Location }
}
$env:PYTHONUTF8='1'
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\run_user_qa.ps1 -Config Debug -QualityPg12
```

Для повторения только PG после актуальной сборки тестов из корня VProject. Использовать одноразовую БД, не передавать `--cluster-dir` с существующими файлами. Скрипт создаёт и удаляет собственный кластер.

```powershell
python tools/test_w7_telemetry_pg12.py --port 55438 --qt-test-exe qt/AiLibTests/debug/W7TelemetryTests.exe --extra-path "$PWD\BUILDSd\bin64\exe" --ui-audit-dir "$PWD\BUILDSd\w8_audit"
```

## Как посмотреть прототип

В AiCore-w8 выполнить следующие команды, если нужен переносимый отчёт по синтетическому примеру после QTest. Вывод хранить в отдельном каталоге на каждый стенд.

```powershell
$demo = Join-Path $PWD ("artifacts\qa\demo-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path "$demo\input" -Force
$line = (Select-String -Path build_cmake/w8ui-test.log -Pattern 'W8_FIXTURE ').Line
$json = ($line -split 'W8_FIXTURE ',2)[1]
$id = ($json | ConvertFrom-Json).answer_id
[IO.File]::WriteAllText("$demo\input\$id.json",$json,[Text.UTF8Encoding]::new($false))
python -m qa.quality.watch --input "$demo\input" --out "$demo\report" --lookback 1
```

Открыть `report\index.html`.

### Автономный режим `AiEngineer` (без VProject, PostgreSQL и Python)

1. В `AiEngineer.exe` открыть `Сервис → Мониторинг качества и телеметрия (W7/W8)…` (`Ctrl+Shift+Q`) или нажать кнопку `📊 Качество: выкл.` в статус-баре.
2. Указать локальную папку и включить чекбокс «Включить локальный мониторинг качества (W8) и телеметрии рантайма (W7)». По умолчанию сбор **выключен**. Тексты запросов, ответов и пути к документам не сохраняются.
3. Данные накапливаются в `<папка>\<answer_id>.json` (с полями R2-01), `<папка>\runtime\daily_metrics.json` и `<папка>\runtime\anomalies.jsonl`.
4. Из диалога доступны 4 готовых вопроса, фильтры по периоду/сборке/операции/причине, очистка просроченных записей (`purgeExpired`) и экспорт **CSV**, **JSON** (без UUID) и автономного **HTML-пакета** (`index.html`, `runtime.html`, `tasks.md`).
5. Для CLI-сценариев:
   - `python -m qa.quality.watch --input <папка> --out <отчёт> --runtime-test --lookback 7` — офлайн-отчёт с `runtime.html` и `dimensions.json`.
   - `python -m qa.quality.upload --input <папка> --dry-run` — предпросмотр без подключения к БД.
   - `python -m qa.quality.upload --input <папка> --service <стендовый_writer> --incremental` — инкрементальная выгрузка (состояние хранится в `<папка>\.upload_state`).
   - Изолированный CLI-пилот: задать `AICORE_SETTINGS_DIR` новым абсолютным каталогом и запустить `AiEngineer.exe --isolated-settings --local-pilot --quality-pilot` (источник `<каталог>\quality`).

У встроенного VProject есть собственная асинхронная доставка через `AiDbWorker`.

На подготовленном стенде применить `qa/quality/outcomes.sql` владельцем с правами на схему. Образец GRANT и изоляции ролей находится в `tools/test_w7_telemetry_pg12.py`. В тестовой политике задать `{"telemetry":{"enabled":true,"environment":"test","feedback_enabled":true}}`. В GUI переключатель доступен при уже настроенной среде test. Для постоянного наблюдения использовать сервис PostgreSQL из отдельной конфигурации чтения без пароля в командной строке.

```powershell
python -m qa.quality.watch --service w8reader --out C:\QA\test01 --runtime-test --lookback 7 --interval-minutes 15
```

Это процесс переднего плана до Ctrl+C. Автозагрузка ОС не устанавливается. Без интервала один проход. Код 0 означает полученные сегодня ответы, 2 — сегодня ответов нет, 1 — ошибка. Для технических метрик W7 нужны соответствующие представления и права. Окно повторного чтения от 1 до 31 дня, более старые изменения автоматически не пересчитываются. Перед обработкой очереди проверять дату и статус `last_check.json`. Снимки отчёта перезаписываются, решения хранить отдельно.

Агент по умолчанию работает по правилам. Пара `--qa-port <порт> --qa-model <модель>` предназначена для отдельно одобренного локального сервера. При ошибке запрос расходует дневную попытку. Модели передаются только код причины, количество, число дней и признак успешной выдачи. Не подключать прокси внешней модели под видом локального сервера.

Для остановки отключить feedback_enabled в политике тестового стенда, проверить обновление клиентов, остановить монитор и отозвать права отправителя. Не удалять данные и не менять аудит ИБ. Для возврата версии использовать согласованную пару хоста и SDK.
