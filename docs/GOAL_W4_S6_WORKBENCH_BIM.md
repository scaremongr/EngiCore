# Goal Wave 4 · Stream 6: Standalone Workbench, Live Preview, 3D Viewer, Twin Reverse-Engineering (`S6-01 .. S6-06`)

Ветка: `goal/w4-standalone-workbench-and-3d-bim` (создана от `origin/main` `5191d88`).
Рабочее дерево: `EngiCore-w4-s6`. Основное дерево `EngiCore` в момент старта занято Потоком 3, поэтому ветка в нём не переключалась.

## Границы файлов потока

Разрешено редактировать и создавать ТОЛЬКО:
- `app/AiStandaloneMainWindow.{h,cpp}`, `app/AiWorkspaceExplorer.{h,cpp}`, `app/AiEngineer.pro`
- `app/AiFirstRunWizard.{h,cpp}` (новый), `app/AiArtifactPreviewPane.{h,cpp}` (новый)
- `src/ui/AiIfc3dViewerWidget.{h,cpp}`, `src/ui/AiOfficeStudioWidget.{h,cpp}`
- `src/core/engineering/AiIfc3dSceneRenderer.{h,cpp}`, `AiIfcBuilder.{h,cpp}`, `AiIfcModelIndex.{h,cpp}`
- `src/core/twin/AiTwinDwgExtractor.{h,cpp}`, `src/core/twin/AiBuildingIr.{h,cpp}`
- `tests/tst_AiTwin.cpp`, `tests/tst_AiWorkbenchUi.cpp` (новый), `tests/AiCoreWorkbenchTests.pro` (новый)
- Только регистрация: `CMakeLists.txt`, `AiCoreAll.pro`, `tools/verify.ps1`, `tools/verify_linux.sh`
- `docs/GOAL_W4_S6_WORKBENCH_BIM.md`

Не трогать: `AiChatDockWidget.*`, `AiChatSessionPane.*`, `AiPlanReviewDialog.*`, `AiParametric3dEngine.*`, `AiStepExchange.*`, `AiMaterialCatalog.*`, `AiIfc2dSlicer.*`, `dwg_core/**`, `AiLlmClient.*`, `AiPdf*`, `AiExcel*`, `AiAgentService.*`, `AiAgentToolSchemas.cpp`. С чатом `app/` общается только через публичный интерфейс `AiChatDockWidget`.

## Очередь карточек (`GOAL_QUEUE`)

| Порядок | ID | Статус | Коммит | Зависимости | Задача и критерий приёмки (DoD) |
|---:|---|---|---|---|---|
| 1 | `S6-01` | `[x]` | — | — | Мастер первого запуска `AiFirstRunWizard`: диагностика ядра, подключение ИИ, рабочая папка. |
| 2 | `S6-02` | `[x]` | — | — | Живая панель предпросмотра `AiArtifactPreviewPane` с автообновлением и выделением области для ИИ. |
| 3 | `S6-03` | `[x]` | — | `S6-02` | Универсальный 3D-инспектор: `.ifc`/`.obj`/`.stl`/JSON, сечения X/Y/Z, рулетка, коллизии. **ВОРОТА CI #1.** |
| 4 | `S6-04` | `[x]` | — | — | Обратный инжиниринг `DWG → Twin`: двухлинейные стены, проёмы с `host_wall_id`, `mech_assembly_v1`. |
| 5 | `S6-05` | `[x]` | — | — | `AiIfcBuilder`/`AiIfcModelIndex`: вальмовая крыша, MEP-трассы, количества и `Pset_*`. |
| 6 | `S6-06` | `[x]` | — | `S6-01..05` | Стенд `AiCoreWorkbenchTests` + `AiCoreTwinTests`. **ФИНАЛЬНЫЕ ВОРОТА CI.** |

## Спецификации

### S6-01 · Мастер первого запуска
- Неблокирующий `QDialog` (`show()`, не `exec()`), пункт `Справка → Мастер быстрой настройки и проверка окружения…`.
- Автопоказ запрещён, если выполнено хотя бы одно условие: `AICORE_SKIP_FIRST_RUN=1`, платформа `offscreen`/`minimal`, профиль LocalPilot, уже сохранён профиль провайдера, мастер ранее завершён или закрыт пользователем.
- Шаг 1: статус `AiDwgCore` (путь, версия, форматы), `QtPdf`, выбор профиля оформления (`RU_GOST`/`ISO_5457`/`ASME_Y14`/`UNIVERSAL`) и темы.
- Шаг 2: фоновая проверка Ollama (`127.0.0.1:11434`) и LM Studio (`127.0.0.1:1234`), CLI через `AiLlmClient::resolveCliExecutable`, облачные API с ключом и `AiLlmClient::testConnection`. Ключ уходит только выбранному провайдеру и хранится штатным хранилищем профилей.
- Шаг 3: рабочая папка или копия демо-проекта из `examples/`, затем `reloadEnterpriseSettings()` и `setRootFolder()`.

### S6-02 · Панель предпросмотра
- Третья панель `mSplitter` (индексы 0 и 1 не меняются), скрыта до первого артефакта; `Ctrl+Shift+P`, меню `Вид`, кнопка в статус-баре.
- `QFileSystemWatcher` с debounce 250 мс, устойчивость к атомарной замене файла (удаление и переименование), бейдж `Обновлено HH:mm:ss`.
- Рендер DWG вне UI-потока; устаревшие результаты отбрасываются по номеру поколения.
- Область ИИ: PNG-кроп и текст привязки (мировые координаты и объекты для DWG; страница, `rect` и текст для PDF), отправка через `sendPromptWithAttachments`.

### S6-03 · Универсальный 3D-инспектор
- `loadModelFile()` для `.ifc`, `.obj` (`o`/`g`/`usemtl`), ASCII/Binary `.stl`, JSON-мешей. Старый публичный API сохраняется.
- Сечение по X/Y/Z с инверсией, рулетка по точкам поверхности, дерево компонентов с `Solo`, габариты.
- Коллизии через `AiSpatialClashEngine`, подсветка, список, `sendClashToAgentRequested(summary, pngPath)`.

### S6-04 · DWG → Twin
- Пары параллельных линий на стеновых слоях, зазор `80..650 мм` → ось и `thickness_mm`; дедупликация, стыковка углов.
- Двери и окна из `INSERT`: `host_wall_id`, `offset_mm`, `width_mm`.
- Автоопределение `mech_assembly_v1`: позиции, спецификация, оси отверстий, габариты; результат проходит валидацию `AiBuildingIr`.

### S6-05 · IFC
- `roof_type == "hip"`: 4 наклонных ската с коньком, для почти квадратного плана шатёр.
- `IfcFlowSegment` (круглое и прямоугольное сечение по 3D-отрезку), `IfcFlowTerminal`, `IfcSystem`.
- `Qto_WallBaseQuantities`, `Qto_SlabBaseQuantities` за вычетом проёмов, `IfcPropertySet` с материалом и маркой.
- Индексирование этих сущностей в `AiIfcModelIndex`, коллизии `MEP vs Structure`.

- Формат сетей в модели, координаты абсолютные в мм (Z от нуля проекта):

```json
"mep": {
  "systems":   [{"id": "K1", "name": "К1 Канализация", "kind": "sewerage"}],
  "segments":  [{"id": "K1-1", "system": "K1", "kind": "pipe", "diameter_mm": 110,
                 "start_mm": [2000, 1000, 500], "end_mm": [2000, 7000, 380], "material": "ПВХ", "mark": "K110"},
                {"id": "P1-1", "system": "P1", "kind": "duct", "width_mm": 400, "height_mm": 200,
                 "start_mm": [1000, 1500, 2800], "end_mm": [9000, 1500, 2800]}],
  "terminals": [{"id": "GR-1", "system": "P1", "kind": "air_terminal", "name": "Решётка",
                 "position_mm": [8000, 4000, 5900], "size_mm": [600, 400, 100]}]
}
```

### S6-06 · Стенд
- `tests/tst_AiWorkbenchUi.cpp` и новые случаи `tests/tst_AiTwin.cpp`; `verify_linux.sh --all`, зелёный `EngiCore Windows CI`.

## Запросы координатору (файлы вне границ потока)

- `app/AiStandaloneHostBridge.{h,cpp}`: переопределить `activeStandardsProfileId()`, чтобы он возвращал `QSettings: standards/default_profile`. Мастер сохраняет выбор, но без этой правки ядро продолжает работать по `RU_GOST`; мастер прямо об этом сообщает.
- `tests/AiCoreUiTests.pro`: добавить `app/AiFirstRunWizard.*` и `app/AiArtifactPreviewPane.*`. Таргет CMake уже обновлён, этот qmake-проект не входит в `AiCoreAll.pro` и в CI.
- `dwg_core/Spatial/TwinDwgExtractor.cs` (Поток 3): список кандидатов проёмов читает поле `block_name`, а элементы `block_inserts` хранят имя в `name`. Поэтому имя блока там всегда пустое, срабатывает только имя слоя. Извлечение в C++ этого больше не требует.
- `src/core/AiAgentToolSchemas.cpp`, `AiAgentService.cpp`: передать в `extract_twin_from_dwg` необязательный аргумент `domain` (`aec_building_v1` / `mech_assembly_v1`). В `AiTwinDwgExtractionOptions` он уже есть, сейчас из чата работает автоопределение.
- `src/core/AiAgentToolSchemas.cpp`, `docs/BUILDING_IR_V1.md`: описать новые списки `mep.systems`, `mep.segments`, `mep.terminals` (формат ниже), чтобы ИИ мог сам заполнять трассы в `save_project_twin`. Чтение, проверка и выгрузка в IFC уже работают.

## Журнал прогресса

- Создана ветка и отдельное рабочее дерево от `origin/main` (`5191d88`).
- `S6-01`, `S6-02`: мастер, панель предпросмотра и таргет `AiCoreWorkbenchTests`. Linux (Qt 6.4.2, offscreen): Workbench 9/9, `AiCoreUiTests` 30/30 до и после правок.
- `S6-03`: OBJ / STL / JSON-сборки, дерево компонентов, сечение X/Y/Z с инверсией, Measure 3D, проверка коллизий. `AiSpatialClashEngine` даёт кандидатов по габаритам, сетки тел подтверждают или отклоняют их. OBJ и STL не хранят единиц: по умолчанию мм, переключается в панели. Ось вверх всегда Z. Linux: Workbench 16/16, `AiCoreUiTests` 30/30, `AiCoreEngTests` 26/26.
- Ворота CI #1 (`5a5f0ad`): `verify_linux.sh --all` на Linux, 11/11 тестовых бинарников, 0 failed, 0 skipped, CAD self-test 148 групп.
- `S6-04`: стены собираются в C++ из граней `walls_raw` и точных вершин полилиний, проёмы из разрывов граней, блоков `INSERT` и дуг. Толщина больше не округляется до 10 мм. До правки план из теста (5 стен, 3 проёма) давал 7 обрезков стен без стыковки углов. Проверка по кругу: первый этаж пилотного дома, модель → DWG → модель, 8 стен и 10 проёмов вернулись с отклонением меньше 1 мм. Сборочный чертёж распознаётся по спецификации и выноскам. Ограничение: у `MULTILEADER` модуль DWG не отдаёт вершины, такая деталь остаётся без координат, о чём есть предупреждение. Linux: `AiCoreTwinTests` 25/25.
- `S6-05`: вальма строится с коньком вдоль длинной стороны (раньше конёк брался только из `ridge_axis`, и на вытянутом поперёк плане получался шатёр с разными уклонами); о замене оси сообщает `warnings` результата. При разнице сторон до 2% строится шатёр. Без отметки конька высота считается по `slope_deg`. В IFC2X3 крыша пишется как `IfcFacetedBrep`, потому что `IfcTriangulatedFaceSet` в этой схеме нет. Количества стен и плит считаются после вырезания проёмов, раньше `NetSideArea` и `NetVolume` стены равнялись брутто. Количества длины имеют явную единицу «метр». Площадь кровли теперь сумма скатов, проекция вынесена в `ProjectedArea`. Проверка: объёмы стены и плиты из `Qto_*` совпадают с объёмом тел, посчитанным `AiIfcGeometryProvider`; концы трасс совпадают с моделью до 0,01 мм; стояк даёт коллизию с плитой, воздуховод со стеной; состав элементов совпадает у C++ и C#.
- Ограничения `S6-05`: объём труб и воздуховодов не выгружается (толщина стенки неизвестна); материал плит и крыши пишется, только если задан в `parameters.slab_material` / `parameters.roof_material`; фитинги на стыках участков не строятся; у `IfcWall`, `IfcDoor`, `IfcWindow` и `IfcOpeningElement` в IFC4 по-прежнему не выписаны необязательные последние атрибуты.
- Ворота CI #1 (`5a5f0ad`) на GitHub Actions: 4 из 4 заданий зелёные, включая Windows / Qt 6.10 (run `51814473651`).
- `S6-06`: локальные ворота на `05e604a`: `verify_linux.sh --all`, 11/11 тестовых бинарников, 0 failed, 0 skipped, CAD self-test 148 групп. Ворота CI #2 (`7664891`, run `51820630858`): 4 из 4 заданий зелёные, включая Windows.
- Плавающее зависание вне границ потока: два предыдущих прогона ворот встали на `tst_AiCore::testUserPerspectiveIteration3E2eExcelAndDarkTheme` (таймаут 600 с). В то же время на том же тесте встали ворота Потока 5, где кода этого потока нет. После перезапуска WSL тот же бинарник проходит, поймать стек зависания не удалось, причина не установлена. Процесс стоял в цикле событий; вероятное место - `AiImageViewerDialog::exec()` из превью PDF: тест ждёт 50 мс и закрывает диалоги один раз.
