# Goal Wave 5 · Stream 2: Raster Scan/Image-to-CAD Vectorizer & 3D Point-Cloud Floorplan/Profile Slicer (`W5-2-01 .. W5-2-06`)

Ветка: `goal/w5-raster-scan-to-cad-and-pointcloud` от `origin/main` `14640e8`.

## Границы файлов потока

Разрешено:
- `src/core/documents/AiRasterToCadVectorizer.h`, `src/core/documents/AiRasterToCadVectorizer.cpp` (новые)
- `src/core/documents/AiPdfVectorExtractor.h`, `src/core/documents/AiPdfVectorExtractor.cpp` (опциональный фоллбэк `vectorizeRasterScans`)
- `src/core/AiCadOfficePdfBooklet.cpp` (проброс `vectorize_raster_scan` в `inspectPdfBooklet`)
- `src/core/engineering/AiPointCloudSlicer.h`, `src/core/engineering/AiPointCloudSlicer.cpp` (новые)
- `tests/tst_AiScanAndPointCloud.cpp`, `tests/AiCoreScanCadTests.pro` (новые)
- Регистрация: `CMakeLists.txt`, `src/core/AiCore.pri`, `AiCoreAll.pro`, `tools/verify.ps1`, `tools/verify_linux.sh`
- Этот бортовой журнал: `docs/GOAL_W5_S2_SCAN_POINTCLOUD.md`

Запрещено:
- `AiAgentToolSchemas.cpp`, `AiAgentService.*`, `AiDomainGuide.*`, `AiEvalEngine.*` (Поток W5-1)
- `src/ui/**` (Поток W5-3)
- `app/**`, `dwg_core/**`, `README*`, `.github/workflows/**` (Поток W5-4)

## Очередь карточек

| Порядок | ID | Статус | Коммит | Зависимости | Задача |
|---:|---|---|---|---|---|
| 1 | `W5-2-01` | `[x]` | `8416fca` | — | Предобработка сканов: бинаризация Sauvola (интегральные изображения `O(W·H)`), speckle removal, `deskew` (`-7°..+7°`, шаг `0.05°`), OCR-маски (`SCAN_TEXT`), карта толщины и скелетизация Zhang-Suen |
| 2 | `W5-2-02` | `[x]` | `7ae5a0d` | `W5-2-01` | Примитивизация скелета: граф ветвлений, Douglas-Peucker, аппроксимация дуг/окружностей (Каса/Пратт -> `CIRCLE`/`ARC`), слияние коллинеарных и штриховых (`SCAN_DASHED`), орто-регуляризация и Т-стыки, слои по толщине, калибровка масштаба, экспорт UTF-8 DXF (`AC1021`) |
| 3 | `W5-2-03` | `[x]` | `f34105a` | `W5-2-02` | Интеграция с `AiPdfVectorExtractor` (`vectorizeRasterScans`), `inspectPdfBooklet` (`vectorize_raster_scan`), `vectorizeImageFile` + **Ворота CI #1** |
| 4 | `W5-2-04` | `[x]` | `085ea7c` | — | `AiPointCloudSlicer`: потоковый чистый C++20 парсер `ASPRS LAS 1.2–1.4` (PDRF 0..3, 6..8, `originShift`), `.xyz`, `.pts`, `.ply` (ASCII/binary LE), 3D Voxel-Grid Downsampling, статистический фильтр выбросов, авто-поиск плоскостей пола/потолка (`detectedHorizontalPlanesZ`) |
| 5 | `W5-2-05` | `[x]` | `d308456` | `W5-2-04` | Горизонтальный срез плана и вертикальный срез профиля, итеративный 2D RANSAC + сшивка стен/контуров, экспорт DXF `AC1021` (`PC_WALL_CONTOURS`, `PC_SLICE_SAMPLES`, `PC_SECTION_PROFILE`, `PC_ELEVATION_GRID`), рендер карты плотности Vision PNG (`renderSlicePreviewPng`) |
| 6 | `W5-2-06` | `[x]` | pending | все | Полный регрессионный стенд `AiCoreScanCadTests` (LAS 1.2/1.4, PLY/XYZ, битые файлы, отмена, PDF-скан -> DXF -> `AiDwgCore`) + **Финальные ворота CI #2** |

## Запросы на интеграцию (для владельцев соседних потоков)

- `AiAgentToolSchemas.cpp` (Поток W5-1): при интеграции добавить параметр `vectorize_raster_scan` (boolean, default `false`) в схему `inspect_pdf_booklet`, а также схемы инструментов для прямой векторизации растров и нарезки облаков точек при необходимости.

## Бортовой журнал

- Создана ветка `goal/w5-raster-scan-to-cad-and-pointcloud` от `origin/main` (`14640e8`).
- `W5-2-01` (`8416fca`): реализован чистый C++20 конвейер предобработки в `AiRasterToCadVectorizer` (Sauvola `uint64_t` integral images `O(W·H)`, 8-связный `speckleRemoval`, coarse-to-fine проекционный `deskew` `-7°..+7°`, OCR-маски через `customOcrCallback`/`AiWindowsOcr`/`tesseract`, точное евклидово преобразование расстояний Meijster и скелетизация Zhang-Suen), зарегистрирован таргет `AiCoreScanCadTests`. `verify_linux.sh --fast`: 4 passed, 0 failed, 0 skipped (38 ms).
- `W5-2-02` (`7ae5a0d`): реализована графовая трассировка скелета (`crossingNumber8` + кластеризация узлов), Douglas-Peucker, алгебраическая аппроксимация Каса/Пратта + Gauss-Newton для `CIRCLE`/`ARC` (включая слияние разорванных осевыми дуг), орто-регуляризация (`0°/90°` и опционально `30°/45°/60°`), слияние коллинеарных и распознавание штриховых (`SCAN_DASHED`), дотяжка углов/Т-стыков, посегментная классификация `SCAN_THICK`/`SCAN_THIN`, калибровка по `dpi+drawingScale` и `referenceSpanPx->referenceLengthMm`, экспорт UTF-8 DXF `AC1021` + `vectorizeImageFile`. Проверено в `AiDwgCore` (`inspect_dwg`, `extract_data`, `modify_geometry`): 6 passed, 0 failed, 0 skipped (653 ms).
- `W5-2-03` (`f34105a`): подключён опциональный фоллбэк `vectorizeRasterScans` в `AiPdfVectorExtractor` (рендер 300 DPI через `QPdfDocument` -> `AiRasterToCadVectorizer`, статистика `raster_vectorization`, делегирование `writeDxf` с сохранением нативных `CIRCLE`/`ARC`/`LINE`/`TEXT`) и проброшен `vectorize_raster_scan` в `AiCadOfficeEngine::inspectPdfBooklet`. **Ворота CI #1 пройдены на 100%**: локальный `verify_linux.sh --all` (16/16 наборов, 0 failed, 0 skipped) + `EngiCore Windows CI` #51955453395 — все 4 задания зелёные (`Hygiene & C# CAD Self-Test`, `Linux .NET 8 CAD Self-Test`, `Linux C++ / Qt6 & CAD Verification`, `Full C++ / Qt 6.10 & CAD Verification` с Desktop + Headless + CMake/qmake SDK sample).
- `W5-2-04` (`085ea7c`): реализован чистый C++20 потоковый парсер облаков точек `AiPointCloudSlicer` (`ASPRS LAS 1.2–1.4` PDRF 0..3, 6..8 с 64-битным счётчиком, `RGB`, `Classification` и `double` `originShift`; `.xyz`, `.pts`, `.ply` ASCII и binary little-endian; потоковый 3D Voxel-Grid Downsampling, O(N) пространственный фильтр выбросов, XY-взвешенный поиск плоскостей пола/потолка `detectedHorizontalPlanesZ`). `verify_linux.sh --fast`: 9 passed, 0 failed, 0 skipped (1082 ms).
- `W5-2-05` (`d308456`): реализованы горизонтальный срез плана (`floorZ + 1.2 м` авто) и вертикальный профиль по произвольной оси, детерминированный итеративный 2D RANSAC + PCA TLS refit с сохранением дверных проёмов (`0.9 м`), орто-регуляризация, коллинеарная сшивка, дотяжка углов, детекция парных граней стен (`wallCenterlines`), экспорт DXF `AC1021` (`PC_WALL_CONTOURS`, `PC_SLICE_SAMPLES`, `PC_SECTION_PROFILE`, `PC_ELEVATION_GRID`) и рендер 2D-карты плотности Vision PNG (`renderSlicePreviewPng`). Проверено в `AiDwgCore`: 11 passed, 0 failed, 0 skipped (1201 ms).
- `W5-2-06`: расширен регрессионный стенд `AiCoreScanCadTests` (LAS 1.2 PDRF 3 с парными гранями стены 0.25 м и `wallCenterlines`, LAS 1.4 PDRF 7 с геодезическим сдвигом `X=500000 м` и 5% выбросов, PLY ASCII/binary LE, XYZ/PTS, битые/усечённые заголовки, отмена `AiToolCancellation`, PDF-скан -> `AiPdfVectorExtractor` -> DXF -> `AiDwgCore`). Локальный `verify_linux.sh --all`: 16/16 наборов (включая `AiCoreScanCadTests`: 12 passed, 0 failed, 0 skipped; `AiCorePdfExcelTests`: 23 passed), `AiEngineer --local-pilot --smoke-test`, out-of-tree `SdkDmsHostSample`, `ctest` 16/16. Запуск финальных ворот CI #2.
