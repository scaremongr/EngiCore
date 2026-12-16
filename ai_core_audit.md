# Ревизия ядра `AiCore` — текущее состояние и план развития

**Репозиторий:** `c:\2_WORK\vproject` (каталог ядра: `ai_core/`, хост-адаптер VProject: `qt/AiLib/`)  
**Ветка / базовый коммит:** `ai-agent-integration` @ `54ed7c32` (серия выделения `d6bbab13`..`54ed7c32`)  
**Объём:** 151 негенерируемый файл внутри `ai_core/`, ~123 775 физических строк кода (C++/Qt 6 + C#/.NET Framework 4.8)  
**Дата ревизии:** 2026-12-16  
**Соглашение о путях и строках:** пути без префикса относятся к `c:\2_WORK\vproject\ai_core/`; номера строк — физические (с учётом пустых строк).

---

## 0. Постановка задачи, цель и инструкция для другой модели / агента

### 0.1. Зачем сделан этот отчёт
`AiCore` выделяется из монорепозитория VProject в самостоятельный, переиспользуемый инженерный AI-SDK (работа с Word/Excel/PDF, CAD/DWG без AutoCAD, OpenBIM/IFC, инженерные расчёты, DLP/безопасность, опциональный Qt-UI и автономное приложение `AiEngineer`).

Этот отчёт фиксирует честный технический срез состояния ядра на коммите `54ed7c32`, чтобы:
1. Понять реальный разрыв между текущим кодом и целевым продуктом (без опоры на заявления в `README.md`).
2. Дать возможность **другой ИИ-модели или инженеру** провести независимую перепроверку выводов (second opinion).
3. Использовать документ как **единую отправную точку (backlog)** для поэтапного исправления и развития ядра.

### 0.2. Целевое состояние (к чему стремимся)
Превратить `AiCore` в **универсальное, безопасное, международное и headless-готовое инженерное агентное ядро**, отвечающее пяти критериям:

1. **Универсальная работа с Word-документами:** чтение с сохранением порядка и стабильных ID, создание и безопасное хирургическое редактирование **любого** DOCX (и смежных форматов) без поломки XML/форматирования, а также полноценное сравнение (`diff` / redline DOCX) и визуальная самопроверка.
2. **Максимально мощное и удобное для ИИ чертёжное ядро:** возможность чертить объекты высокой сложности без искусственных ограничений, корректная работа в любых единицах (мм/м/дюймы), достоверный рендер и оптимально спроектированные инструменты (полноценный sandboxed JS, OSNAP, компактные и точные схемы, замкнутый цикл проверки), позволяющие агентам полностью раскрывать потенциал.
3. **Enterprise-безопасность для работы с облачными агентами:** проектные организации должны быть защищены от утечки внутренних данных при подключении облачных LLM — безопасные настройки по умолчанию, непробиваемый DLP-контур (включая отсутствие демаскирующих оракулов и защиту изображений/Vision), жёсткие GPO-политики, устойчивость к косвенным prompt-инъекциям, файловый sandbox и надёжный аудит.
4. **Универсальность без привязки к ГОСТ и РФ:** нейтральное ядро, пригодное для проектных организаций по всему миру — подключаемые пакеты стандартов (`StandardsPack`: ГОСТ/СПДС, ISO/DIN, ASME/AIA и т.д.) и пакеты DLP/резидентности (`DlpPack`), полноценная локализация (i18n), отсутствие «зашитого» VProject и понятный путь к кроссплатформенности.
5. **Настоящий headless SDK:** агентный цикл, Plan Mode, DLP-обёртка и компакция контекста находятся в `AiCore` (без зависимости от `QtWidgets`), доступны единым образом для UI, eval-ов, планировщика и внешних хост-приложений, а тесты и документация соответствуют коду.

### 0.3. Как работать с этим отчётом (для другой LLM / агента)

#### Режим A — Независимая проверка (second opinion / re-audit)
* Не принимайте выводы и номера строк на веру — проверяйте первоисточники на коммите `54ed7c32` (или актуальном `HEAD`, сверяя дифф от `54ed7c32`).
* По каждому проверенному пункту возвращайте статус: **Подтверждено** / **Опровергнуто** / **Уточнено** (с указанием точной строки и причины), а также раздел **Пропущено** для новых находок, не попавших в отчёт.
* В первую очередь перепроверьте все пункты `CRITICAL` / `HIGH` из раздела 4, критические баги Word (раздел 2.5) и CAD (раздел 3.3), а также расхождения с `README.md`.

#### Режим B — Реализация доработок по отчёту
* Двигайтесь строго по этапам **`P0 → P1 → P2`** (раздел 7) небольшими, изолированными и проверяемыми коммитами; не смешивайте `P0`-исправления безопасности с масштабным рефакторингом.
* Перед правкой каждого пункта откройте актуальный код (и смежные места в `qt/AiLib/`, если меняется публичный контракт `AiCore` / `IAiHostBridge` / JSON-схемы инструментов).
* Не ломайте существующий адаптер `qt/AiLib` и совместимость имён инструментов/ключей, пока пользователь явно не подтвердил обратное.
* Не трогайте не относящиеся к `AiCore` локальные неотслеживаемые каталоги в корне репозитория (`.vscode/`, `third_party/qcustomplot/`).
* После каждого блока правок запускайте релевантные проверки (сборка `AiCore`/`AiDwgCore`, `AiDwgCore.exe --self-test`, `AiCoreTests`, `tools/run_ai_tests.ps1`) и честно сообщайте, что именно было запущено, а что — нет.
* Не начинайте крупные архитектурные ветки `P1`/`P2` без ответа пользователя на открытые развилки ниже (или явного указания).

### 0.4. Открытые решения (уточнить у пользователя до старта `P1`/`P2`)
1. **Судьба `create_dwg_drawing`:** удалить полностью из `AiCore` или оставить за жёстким явным подтверждением выполнения сырого AutoLISP?
2. **Архитектура Word-движка:** развивать текущий C++/Qt `QDomDocument`-движок или вынести OOXML-операции в `.NET` OpenXML SDK sidecar (в пару к `AiDwgCore`)?
3. **Приоритет в CAD:** сначала довести 2D-стек до промышленного уровня (настоящий JS-движок, `.NET 8/9` + `SkiaSharp`, `UnitContext`, классические правки, полный рендер/ACI) или закладывать поддержку 3D/ACIS?
4. **Платформы, стандарты и совместимость:** нужны ли Linux/macOS в ближайшем горизонте; какие первые международные стандарты выбрать помимо ГОСТ/СПДС (`ISO 19650 / DIN` vs `ASME / AIA`); требуется ли обратная совместимость с VProject-именами инструментов и ключей (`build_gost_docx`, `plot_id`, `gost_sheet`) через алиасы?

### 0.5. Границы и ограничения этого отчёта
* Ревизия выполнена **статическим анализом исходного кода** (без сборки, запуска `ctest`/`AiDwgCore --self-test` и live-LLM прогонов `AiEvalEngine`).
* Основной фокус — каталог `ai_core/`; хост-адаптер `qt/AiLib/` проверялся только на границах интеграции.
* Оценки объёма схем в токенах (~3.5–4 байта/токен для компактного JSON) — ориентировочные.
* На момент коммита `54ed7c32` также замечено, что в `packaging/windows/collect-client.ps1` исчез UTF-8 BOM в строке 1 — при запуске под Windows PowerShell 5.1 кириллические строки в этом скрипте стоит перепроверить.

---

## 1. Сводная оценка зрелости

`AiCore` — впечатляюще функциональный **инженерный MVP для 2D-черчения и выпуска документации по ГОСТ/СПДС под Windows**. Ядро уже умеет работать с DWG без AutoCAD, собирать и рецензировать DOCX/XLSX, выполнять пространственный анализ и диффы чертежей, проверять IFC и имеет продуманную заготовку DLP-щита.

Однако как **универсальный, безопасный, международный и headless-готовый агентный SDK** ядро сейчас не готово к промышленному внедрению без целевых доработок.

| Направление | Оценка | Короткий вердикт |
|---|---:|---|
| **Word-движок** | **5.5 / 10** | Хороший ГОСТ-MVP (рамка, штампы 5/6, автоширины таблиц, комментарии, базовый Track Changes), но не универсальный редактор: без OOXML SDK/валидации, хрупок на сложных DOCX, нет полноценного diff/redline. |
| **Чертёжное ядро (CAD)** | **7.0 / 10** *(для 2D ГОСТ)* / **4.5 / 10** *(«что угодно»)* | Очень сильный 2D-стек в миллиметрах (CSG, макросы, `cad_script`, R-tree, MEP, Vision-цикл, интерактивная студия). Нет 3D, части базовых 2D-примитивов/редакторов, слабая поддержка метровых чертежей, GDI+ и самописный JS. |
| **Безопасность и DLP** | **3.5 / 10** *(для enterprise с облаками)* | Хороший фундамент (`AiDlpVault` в RAM, GPO-хуки, DPAPI, SSRF-проверка, очистка EXIF), но сейчас **небезопасно** при косвенных prompt-инъекциях и в строгих контурах: всё выключено по умолчанию, есть RCE в Plan Mode, DLP-оракул, обходы GPO и произвольное чтение/запись файлов. |
| **Универсальность (не-ГОСТ / i18n)** | **3.0 / 10** | Сильно привязано к РФ/ГОСТ/СПДС/152-ФЗ, русскому языку и Windows. При этом геометрическое и базовое OOXML-ядро уже универсально — слой стандартов можно вынести в подключаемые пакеты. |
| **Общая архитектура SDK** | **5.0 / 10** | Чистые границы линковки (`AiCore` без `QtWidgets`, `AiCoreUi` без `QtSql`), но главный агентный цикл живёт внутри 11 196-строчного виджета `AiChatSessionPane.cpp`, схемы инструментов раздуты (~27–31K токенов), а `README.md` расходится с кодом. |

> [!CAUTION]
> **Главные блокеры до любого внешнего пилота (P0):**
> 1. **RCE без подтверждения в Plan Mode:** скрытый инструмент `create_dwg_drawing` принимает произвольный `accoreconsole_path` и сырой AutoLISP `lisp_or_script`.
> 2. **Демаскирующий оракул DLP за 1 ход:** `cad_script` (и офисные/DWG-редакторы) получают **размаскированные** токены и возвращают `script_log` обратно в облачную LLM.
> 3. **Произвольное чтение/запись и утечка NTLM-хешей через UNC (`\\attacker\share`):** нет единого файлового sandbox для инструментов чтения, а санитайзер путей записи в Plan Mode пропускает 5 выходных ключей.
> 4. **Обход SQL-фильтра (`E'\' '`)**, **инъекция PowerShell 5.1 через типографские кавычки** в fallback-распаковке ZIP и **`manage_schedule` с флагом `readOnly = true`**.
> 5. **Приватность выключена по умолчанию:** активный профиль — `openrouter` (зарубежное облако), `dlpMaskingScope = Off`, `blockVisionScope = Off`, `webSearch.enabled = true`.

---

## 2. Полнота работы с Word-документами

**Как устроено сейчас:** сторонних OOXML-библиотек нет (ни OpenXML SDK, ни `python-docx`). Генерация собрана строковыми шаблонами (`WordOoxml` в [AiCadOfficeEngine.cpp](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L2377-L4496)), правки — через `QDomDocument` в [AiWordProEngine.cpp](file:///c:/2_WORK/vproject/ai_core/src/core/AiWordProEngine.cpp), распаковка — через внешний `tar.exe` с fallback на PowerShell `ZipFile`, упаковка — свой C++ ZIP-писатель на `qCompress`, конвертация `.doc`/`.rtf` и PDF — через Windows Word COM с fallback на `soffice` (только для PDF).

### 2.1. Доступные инструменты и реальные пробелы
Агенту доступны: `read_document_content`, `inspect_word_structure`, `edit_word_document`, `review_word_document`, `build_gost_docx`, `merge_word_documents`, `convert_to_pdf`, `build_expertise_response_docx`, `generate_iul_docx`, `assemble_expertise_booklet`, `audit_project_consistency`, `compare_document_versions`, `parse_expertise_remarks`.

* **Не реализованы в standalone `ai_core`** (зависят от хост-плагина, но заявлены в схемах): `template_plot_id`, `organization_logo_plot_id`, `image_plot_id`, `plot_id*`/`version_*` в `compare_document_versions`. Инструмент `inspect_document_images` отвергает Word ([AiCadOfficeEngine.cpp:2374](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L2374)).
* **Мёртвые ссылки:** `generate_word_from_template` упоминается в UI и eval, но отсутствует в ядре.
* **Форматы:** полноценно поддерживается только `.docx`.
  * `.docm`/`.dotx`/`.dotm`: **ломаются при сохранении** — [AiCadOfficeEngine.cpp:4604](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L4604) принудительно меняет расширение на `.docx`, не обновляя `[Content_Types].xml` и не удаляя `vbaProject.bin` (Word отказывается открывать).
  * `.doc`: редактируется только через MS Word COM; без Word fallback на C++ ([AiCadOfficeEngine.cpp:380-660](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L380-L660)) читает только плоский текст в CP1251 без таблиц и структуры. Fallback на LibreOffice для `.doc` → `.docx` отсутствует.
  * `.rtf`: парсер жёстко зашит на CP1251, игнорирует `\ansicpg` и `\binN`.
  * `.odt`: читается/редактируется с отказом, но внезапно конвертируется в PDF через LibreOffice.

### 2.2. Чтение и адресация
* **Нарушен порядок чтения:** `readDocumentContent` ([AiCadOfficeEngine.cpp:1547-1679](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L1547-L1679)) разделяет абзацы и таблицы в два разных массива (`paragraphs` и `tables`) — агент не видит, к какому заголовку относится таблица.
* **Слепые зоны:** пропускаются блочные `<w:sdt>` (современные титульники и оглавления), вложенные таблицы, сноски (`footnotes`/`endnotes`), `core.xml`/`app.xml`, стили, нумерация списков, URL гиперссылок, закладки, поля, формулы OMML (`m:t`), `w:tab`/`w:br`/`w:delText`, метаданные изображений, диаграммы и OLE. Из-за `mc:AlternateContent` текст в современных надписях (textbox) **дублируется** (`mc:Choice` + `mc:Fallback`).
* **Нет стабильных ID:** `inspect_word_structure` выдаёт позиционные индексы (`element_index`, `table_index`), а не `w14:paraId`. При пакетном редактировании удаление/вставка одного блока сдвигает все последующие индексы внутри того же вызова.
* **Track Changes при инспекции:** возвращается только булев флаг `has_track_changes` — список самих правок, авторов, дат и текста «было/стало» не извлекается.

### 2.3. Создание (`build_gost_docx`) и универсальность редактирования
**Ответ на вопрос «можно ли редактировать любой файл как угодно?» — нет.**

* **Создание:**
  * Сильные стороны: реальная рамка и штампы ГОСТ Формы 5/6, смешанные листы А4/А3 (только при сборке с нуля, не из шаблона), продуманный алгоритм автоширин столбцов таблиц (`colspan`/`rowspan`, `w:tblHeader`, `w:cantSplit`), встроенные картинки, реальное поле `TOC` (`w:dirty="true"`).
  * Ограничения: везде жёстко зашит шрифт **`Times New Roman`**; нет цвета текста, подчёркивания, кастомных стилей, межстрочных интервалов; **списки ненастоящие** (символы `"– "` и `"1. "` без `word/numbering.xml`, нет многоуровневости); нет верхних колонтитулов, произвольных нижних колонтитулов, форматов кроме A4/A3, водяных знаков, гиперссылок, закладок, перекрёстных ссылок, автонумерации `SEQ`, сносок, формул OMML, диаграмм, фигур/надписей, обтекания картинок, векторных SVG/EMF и вложенных таблиц.
* **Редактирование произвольного DOCX:**
  * Нет адресного `edit_paragraph(id, ...)` и перестановки блоков; нет regex / регистронезависимого / ограниченного областью поиска-замены.
  * Нет редактирования **столбцов** таблиц (вставка/удаление/ширина), объединения/разбиения ячеек, правки таблиц в **колонтитулах (то есть в самих ГОСТ-штампах!)**, сносках и вложенных таблицах. `edit_table_cells` удаляет всех потомков `<w:tc>` кроме `<w:tcPr>` (сносит закладки, картинки, комментарии и вложенные таблицы).
  * Нет замены/удаления/масштабирования существующих картинок; нет редактирования стилей, тем, нумерации, полей страницы, колонок и колонтитулов.
  * Комментарии: только создание, привязка строго к **целому абзацу** (не к подстроке), нет веток/ответов (`commentsExtended.xml`), резолва и удаления.
  * Track Changes: только вставка/удаление текста; нет списка, принятия (`accept`) и отклонения (`reject`) правок.
  * **Нет атомарности и XSD/OPC-валидации:** все открытые XML-части пересериализуются безусловно, даже если не менялись.

### 2.4. Diff, сравнение и визуальная проверка
* Единственный инструмент — `compare_document_versions` ([AiEngineeringTools.cpp:2021-2225](file:///c:/2_WORK/vproject/ai_core/src/core/AiEngineeringTools.cpp#L2021-L2225)). Он работает как **плоский построчный LCS-diff** (с потерей порядка абзацы/таблицы и всех слепых зон чтения).
* **Критичный баг обрезки:** запрашивает `max_chars = 180000` ([L2054](file:///c:/2_WORK/vproject/ai_core/src/core/AiEngineeringTools.cpp#L2054)), но `readDocumentContent` молча режет до **`50000`** ([AiCadOfficeEngine.cpp:1373](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L1373)). Любые отличия после 50 тыс. символов игнорируются — документ может быть объявлен `identical: true`!
* **Чего нет:** пословного/посимвольного diff, структурного diff таблиц по ячейкам, diff форматирования/стилей, **генерации redline-DOCX** (с `w:ins`/`w:del` или через Word COM `CompareDocuments`), визуального постраничного diff.
* **Превью:** `preview_pages` (0..4, только с 1-й страницы, нет `start_page`, только JPEG) доступен лишь через `convert_to_pdf` / `also_export_pdf=true`. В [AiPlanReviewDialog.cpp:2653-2765](file:///c:/2_WORK/vproject/ai_core/src/ui/AiPlanReviewDialog.cpp#L2653-L2765) Word показывается только как плоский текстовый HTML-diff (игнорируя `companionImages`, которые уже отрендерены, и блокируя UI-поток).

### 2.5. Ключевые функциональные баги Word
1. **Пустые ГОСТ-штампы в каждом ИУЛ и отчёте ГИПа:** [AiDeliverableEngine.cpp:251-259](file:///c:/2_WORK/vproject/ai_core/src/core/AiDeliverableEngine.cpp#L251-L259) передаёт `cipher`, `object_name`, `with_frame`, тогда как [buildGostDocx](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L5804-L5848) читает `code`, `project_name`, `include_gost_frame`.
2. **`review_word_document` теряет правки в колонтитулах/штампах и сносках:** [AiWordProEngine.cpp:1791-1796](file:///c:/2_WORK/vproject/ai_core/src/core/AiWordProEngine.cpp#L1791-L1796) переносит `replacements` в `tracked_replacements`, а те применяются только к `word/document.xml` ([L1759](file:///c:/2_WORK/vproject/ai_core/src/core/AiWordProEngine.cpp#L1759)).
3. **Баг split-run замены:** [AiCadOfficeEngine.cpp:4720](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L4720) пропускает меж-run проход по всему абзацу, если в этом же абзаце сработало хотя бы одно совпадение внутри одного run. А в tracked-замене (`AiWordProEngine.cpp:899-961`) `w:proofErr` / `w:lastRenderedPageBreak` / `w:bookmarkStart` рвут склейку run-ов.
4. **`merge_word_documents` может портить XML:** не копирует `xmlns:*` и `mc:Ignorable` из присоединяемых документов ([L1880](file:///c:/2_WORK/vproject/ai_core/src/core/AiWordProEngine.cpp#L1880)), не мержит `styles.xml`, `numbering.xml`, сноски, диаграммы, OLE и `w:sectPr`, оставляет висячие ссылки `w:footnoteReference`.
5. **Коллизии ID:** `wp:docPr/@id` захардкожен в `100`, а `w:id` комментариев и ревизий стартуют с `0`/`10`/`100` без сканирования существующих ID.
6. **Небезопасный Word COM / LibreOffice:** нет мьютекса вокруг COM (гонка по PID `WINWORD.EXE`), у LibreOffice нет `-env:UserInstallation=...` (конфликт при параллельном запуске или открытом GUI).
7. **Несоответствие JSON Schema:** `wordBlockItemSchema` типизирует `rows` как `array<array<string>>`, хотя движок ждёт объекты `{text, colspan, rowspan, ...}` — на строгих шлюзах объединённые ячейки блокируются.

---

## 3. Чертёжное ядро (`AiDwgCore` / `AiDwgEngine`)

> [!IMPORTANT]
> **Расхождение с `README.md`:** [README.md:11](file:///c:/2_WORK/vproject/ai_core/README.md#L11) заявляет `Jint JS CAD` и `SkiaSharp/PDF`. В [AiDwgCore.csproj:46-48](file:///c:/2_WORK/vproject/ai_core/dwg_core/AiDwgCore.csproj#L46-L48) подключены только `ACadSharp 3.8.67`, `Newtonsoft.Json 13.0.3` и `PdfPig 0.1.9`. JS-движок — **самописный AST-интерпретатор** (`CadScriptInterpreter.cs`), растр — **Windows-only GDI+** (`System.Drawing`), PDF/SVG — самописные бэкенды.

### 3.1. Что уже сделано очень хорошо
* **Постоянный IPC-демон + LRU-кеш:** `AiDwgCore.exe --server` по пайпам с Win32 Job Object (`KILL_ON_JOB_CLOSE`), кеш на 80 документов / 512 МБ (проверка mtime+size, мутации идут в обход кеша).
* **Сильный 2D-стек без AutoCAD:** ~36 тыс. строк C#, 10 ГОСТ/СПДС-макрогенераторов, ~65 параметрических УГО (`GostSymbols.cs`), 2D CSG (`PolygonBoolean2D.cs`), многовидовые листы PaperSpace с автодокингом таблиц и примечаний (`GostSheetGenerator.cs`), обход бага ACadSharp с `TableEntity` через предрендеренные блоки `*T_AIDWG_*`.
* **Замкнутый цикл самопроверки:** `DrawingQualityScorer` (оценка 0–100 + конкретные правки), авторендер PNG с координатной сеткой, `show_handles`/`highlight_handles`, `AiToolLoopGuard`.
* **Настоящие (не заглушки) движки анализа:** `RTree2D`, `SpatialIndexer` (выдаёт точные координаты/углы и восстанавливает пунктирные прямоугольники), 4-фазный `DwgDiffer` с облаками изменений, `TopologyEngine`, `MepNetworkAnalyzer`, `BoqTakeoffEngine`, `ProjectCoordinator`, `AnnotationLayoutSolver`.
* **Интерактивная CAD-студия разметки:** тайлы высокого разрешения, точная обратная проекция PaperSpace Viewport (включая `TwistAngle`), привязки OSNAP (`E`/`M`/`C`/`I`) и прямая отправка разметки в мультимодальный чат.

### 3.2. Можно ли начертить «что угодно»?
**Нет.** Текущее ядро отлично подходит для **2D-чертежей в миллиметрах по ГОСТ/СПДС** (планы, схемы, профили, аксонометрия, фермы, узлы, спецификации, листы), но упирается в жёсткий потолок на:

* **Любом 3D:** нет `Solid3d`/ACIS, поверхностей, мешей, `Face3D`, `Polyline3D`, `Region`, `Helix`, UCS, `extrude`/`revolve`/`loft`/`sweep` и даже Z-координат в `cad_script`. Рендер строго 2D XY сверху.
* **Недостающих 2D-примитивах и свойствах:** `leader`/`mleader` взрываются в отдельные примитивы (не нативные); нет создания `Ray`, `XLine`, `Point`, `MLine`, `RasterImage`, `Tolerance` (GD&T), `Group`, `DrawOrder`, `PlotStyle`/CTB, `Transparency`, градиентных/ассоциативных штриховок, рациональных NURBS-весов при создании, динамических блоков, аннотативного масштабирования, параметрических ограничений, полигональной обрезки и `VPFreeze`/`TwistAngle` при создании новых Viewport.
* **Классических CAD-операциях правки:** нет `trim`/`extend`/`fillet`/`chamfer` между сущностями, `join`, `break`, редактирования вершин (`PEDIT`), правки ячеек таблиц, `align`, `explode`/boolean по handle в `modify_geometry`, атомарного `undo`/отката.
* **Метровых чертежах (и вообще единицах ≠ мм):** системно зашиты миллиметровые пороги (`Math.Max(0.5, h)` для текста удваивает 0.25 м в 1:100, `clusterTol >= 30`, `minSegmentLen >= 100`, `dimClear >= 150`, `gap >= 0.5`, `tol >= 0.1` и др.). А `DetectImplicitRectanglesFromLines`, наоборот, зашит под метры.
* **Round-trip и сложной графике:** детектор прокси-объектов не ловит ACIS `Solid3d`, динамические блоки (`*U*`), аннотативность, ограничения, `MLine`, `Ole2Frame`, подложки PDF/DWF, `XData`/`XRecord`. Для `modify_dwg_geometry`, `cleanup_geometry`, `add_revision_clouds` и `build_dwg_drawing` вообще нет fallback на `accoreconsole`. А `audit_purge_dwg` в standalone-режиме молча игнорирует `audit`, `purge_regapps`, `purge_all`, `reset_scales`, чистя только пустые слои.
* **Рендеринге и печати:**
  * [DwgRenderer.cs:904-915](file:///c:/2_WORK/vproject/ai_core/dwg_core/DwgRenderer.cs#L904-L915) маппит только **8 из 255 цветов ACI** — остальные 246 (включая ACI 30 из IFC/GIS-конвертеров) рисуются чёрными.
  * Нет SHX-шрифтов, игнорируется inline-форматирование MText (`\f \H \C \W \Q \L \S`), нет `.ctb`/`.stb`. GDI+ рисует курсив `ISOCPEUR Italic`, а PDF-бэкенд — прямой `shear=0.0` и встраивает весь `.ttf` целиком без сабсеттинга (и ставит `%PDF-1.4` при использовании `/OCProperties` из PDF 1.5).
  * При 250 000+ сущностей рендер молча обрезается без флага в JSON; при `show_handles=true` **отключается R-tree отсечение**; `Box2D.Include` молча отбрасывает координаты `> 1e9` (проблема для геодезических координат в мм).

### 3.3. Оптимальны ли инструменты для раскрытия потенциала ИИ-агентов?
Есть серьёзный разрыв между богатой реализацией и эргономикой LLM:

1. **Самописный JS (`CadScriptInterpreter`) ломает привычный LLM код:** нет `switch/case`, `do..while`, `?.`, `??`, побитовых операторов, `class`/`this`, `RegExp` (литерал `/.../` парсится как деление!), `Map`/`Set`, `Infinity`/`NaN`, `Array(n)`/`new Array(n)`, `{...spread}`, деструктуризации параметров и `for (const {x,y} of ...)`, `Object.assign`, `str.indexOf`/`repeat`/`match`, `arr.fill`/`flatMap`. `return`/`break`/`continue` реализованы через **бросок C#-исключений**; `Array.sort` — `O(N²)`; `cad.query` — линейный скан.
   * *Риск DoS/OOM:* `arr[10000000] = 1` и `"a".padStart(1e8)` обходят `Tick()`, а `PolygonBoolean2D` выполняется вне таймаута 3 с.
2. **Несоответствия схем и «тихие» потери:**
   * `modify_dwg_geometry` ([AiDwgEngine.cpp:2353](file:///c:/2_WORK/vproject/ai_core/src/core/AiDwgEngine.cpp#L2353)) **молча игнорирует `cad_script`**, если передан непустой массив `operations`.
   * В `DwgGeometryModifier.cs:884` нет `default:` — неизвестные `action` молча пропускаются. В схеме `modify_dwg_geometry` не упомянуты 4 уже реализованных действия (`stretch`, `offset`, `clip_to_polygon`, `match_properties`).
   * В `AiDwgEngine.cpp:1705-1706` (`editDwgAttributes`), `1871-1872` (`replaceDwgText`) и `2422` (`modifyDwgGeometry`) при `0` изменениях удаляется `outPath` — **если `output_path == file_path`, удаляется исходный DWG пользователя!**
3. **Раздутые схемы и фрагментация:** 17 прямых DWG-инструментов занимают **43.1%** всего файла схем (~49 КБ). При прикреплении *любого* `.dwg`/`.dxf` одновременно включаются и `dwg_analysis`, и `dwg_edit` (**57.3%** всех схем, ~15K+ токенов), даже если пользователь просил только «посмотри штамп». Роутер ключевых слов понимает только русский.
4. **Недостающие петли обратной связи:**
   * Нет OSNAP-инструмента для самой LLM (хотя `InteractiveSceneExporter` уже умеет вычислять `E`/`M`/`C`/`I`).
   * Авто-кроп после `modify_dwg_geometry` жёстко зашит на `layout: "Model"` (ломает PaperSpace).
   * Нет редактируемой in-memory сессии с `undo` — каждая правка заново читает файл с диска, сохраняет, сбрасывает кеш, а `DwgBuilder` перечитывает сохранённый DWG дважды для экспорта и рендера.
5. **Конвертеры (`PdfToDwg`, `IfcStep`, `GisToDwg`):** все реальные, но частичные. `IfcStepEngine` — это только **BIM IFC**, не машиностроительный STEP AP203/214/242 (`.stp`/`.step` отвергаются), он не режет проёмы в стенах (`IfcRelVoidsElement`) и дублирует C++ `AiBimEngine`.

---

## 4. Безопасность и защита данных (DLP)

### 4.1. Что уже реализовано достойно
* **Таблица соответствий DLP (`AiDlpVault`) хранится строго в RAM** и очищается при смене сессии; локальная история сообщений пользователя не портится.
* **Span-based непересекающийся движок** с `prefixKey3`-индексом и маскированием JSON с учётом имён ключей.
* **Нет логирования сырых промптов и API-ключей** (всё логирование в коде — один `qWarning` на ошибке DPAPI).
* **EXIF/XMP/IPTC автоматически вычищаются** со всех Vision-изображений (перекодирование через `QImage`).
* **Нет XXE** (в Qt 6 `QDomDocument` работает поверх `QXmlStreamReader` без внешних сущностей; в `dwg_core` нет `XmlDocument`/`BinaryFormatter`).
* Безопасный `ExprParser`, `AutomationSecurity=3` в Office COM, `UserAccessOption` на `QLocalServer`, экранирование HTML в рендерере чата.

### 4.2. Критические и высокие уязвимости

| Уровень | Вектор / Проблема | Место в коде | Суть риска |
|---|---|---|---|
| **CRITICAL** | **RCE без подтверждения в Plan Mode** | [AiDwgEngine.cpp:571-575](file:///c:/2_WORK/vproject/ai_core/src/core/AiDwgEngine.cpp#L571-L575), `AiCadOfficeEngine.cpp:5469-5564`, `AiAgentService.cpp:1171`, `AiChatSessionPane.cpp:4557` | Скрытые `create_dwg_drawing` / `extract_dwg_spec_data` принимают `accoreconsole_path` (запуск любого EXE или `\\attacker\share\evil.exe` с утечкой NTLM) и сырой AutoLISP `lisp_or_script` (`(startapp "powershell.exe" ...)`). В Plan Mode исполняются **без подтверждения**. |
| **CRITICAL** | **DLP-оракул за 1 ход** | `AiChatSessionPane.cpp:8684-8699`, `CadScriptEngine.cs:91,255`, `AiDlpVault` (`AiPrivacyShield.cpp:657-659`) | Перед запуском локальных инструментов токены **размаскируются**. Инъекция вызывает `cad.log('[ИНН_1]'.split('').join('-'))` — `script_log` возвращает `7-7-0-1-...`, DLP его не видит и шлёт в облако. Последовательные ID (`_1.._N`) позволяют выкачать весь vault за 1 вызов. Аналогично работают Excel-формулы `=MID(...)` и посимвольная замена в Word/DWG. |
| **CRITICAL** | **Произвольное чтение файлов и NTLM-утечка** | `AiCadOfficeEngine.cpp:1366`, все `inspect_*`/`audit_*` | Только `list_attached_folder` проверяет прикреплённые папки. `read_document_content` читает любые локальные `.ini/.cfg/.json/.xml/.yaml/.log/.sql/.bat/.ps1/.txt` (включая чужие **незашифрованные сессии** `%APPDATA%\...\AiSessions\*.json`!) и инициирует SMB/NTLM на `\\attacker\share`. |
| **CRITICAL** | **Обход `isSafeReadOnlySql`** | [AiAgentService.cpp:1441-1517](file:///c:/2_WORK/vproject/ai_core/src/core/AiAgentService.cpp#L1441-L1517) | Не обрабатывает PostgreSQL `E'...'` (`SELECT E'\' '; DROP TABLE ...; --'`). Отсутствуют в запрете `query_to_xml*`/`table_to_xml*`/`set_config`/`current_setting`/`pg_stat_activity`. |
| **CRITICAL** | **Обход GPO-политик** | [AiPrivacyShield.cpp:509-601](file:///c:/2_WORK/vproject/ai_core/src/core/AiPrivacyShield.cpp#L509-L601) | При включённом `ForceDlpMaskingScope` все **5 чекбоксов категорий DLP не заблокированы** — пользователь снимает их и полностью выключает маскирование при зелёном бейдже GPO. Не лочатся `proxy`, `confidentialAllowRussian`, `webSearch.*`, `ignoreSslErrors`, `Autonomous`, MCP bridge, `allowedBaseUrls`. |
| **CRITICAL** | **Произвольная запись в Plan Mode / `readOnly`** | `AiChatSessionPane.cpp:4589-4609, 9433` | Санитайзер проверяет только 8 ключей и пропускает `export_report_xlsx`, `output_xlsx`, `output_png`, `output_revcloud_path`, `output_spec_dwg` (в т.ч. у `readOnly=true` инструментов IFC). |
| **HIGH** | **Default-off / fail-open** | [AiPrivacyShield.h:57-90](file:///c:/2_WORK/vproject/ai_core/src/core/AiPrivacyShield.h#L57-L90) | По умолчанию: `openrouter`, `allowedPolicy = All`, `dlpMaskingScope = Off`, `blockVisionScope = Off`, ZDR выключен, `webSearch.enabled = true`, `allowedDomains = ""`. |
| **HIGH** | **PowerShell 5.1 command injection** | [AiCadOfficeEngine.cpp:1313-1325](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp#L1313-L1325) | `psQuote` удваивает только ASCII `'`. PowerShell 5.1 считает разделителями также Unicode-кавычки `‘ ’ ‚ ‛` (допустимые в именах файлов Windows). Нет лимитов против ZIP-бомб. |
| **HIGH** | **`manage_schedule` помечен `readOnly=true`** | [AiAgentToolSchemas.cpp:1189](file:///c:/2_WORK/vproject/ai_core/src/core/AiAgentToolSchemas.cpp#L1189) | Prompt-инъекция или read-only MCP-клиент может тихо создавать/запускать cron-задачи (`reveal_mode: "background_badge"`). |
| **HIGH** | **Обходы конфиденциальности и веб-DLP** | `AiChatSessionPane.cpp:9316-9356`, `AiWebTools.cpp:1213-1494` | `search_web_images` с локальным SearXNG пропускает `LocalOnly`/DLP и при `<6` результатах идёт в публичные Wikimedia/Openverse и внешние CDN. Проверки конфиденциальности идут **до** `normalizeToolArguments` (`doc_id`/`proj_id`/`q` обходят их). Флаг конфиденциальности сессии теряется после перезагрузки и компакции. |
| **HIGH** | **`AiEvalEngine` без DLP/Vision/ZDR** | `AiEvalEngine.cpp:3254-3702` | Не вызывает `prepareOutboundMessages`, не блокирует Vision, не ставит ZDR, не логирует разрешённые запросы. |
| **HIGH** | **Подмена уровня доверия и TLS GigaChat** | `AiPrivacyShield.cpp:2040-2073`, `AiLlmClient.cpp:964, 1330` | Любой `*.ru` с хинтом GigaChat/Yandex или поддомен `*.cloud.ru` считается `RussianCloud`. Пресет `gigachat` **отключает всю проверку TLS** (`ignoreSslErrors = true`) вместо доверия корневому сертификату Минцифры. |
| **HIGH** | **Подмена внутренних `_`-ключей и MCP-мост** | `AiBridgeServer.cpp`, `AiAgentService.cpp:1808` | MCP и Eval не вычищают `_allowed_folders`/`_no_db_upload` из входа (можно передать `["_allowed_folders": ["C:\\"]]`). MCP Named Pipe стартует безусловно, без bearer-токена и без `PIPE_REJECT_REMOTE_CLIENTS`. |

### 4.3. Системные ограничения DLP для проектных организаций
* **Vision — «всё или ничего»:** нет пиксельного/векторного ретуширования штампов, подписей, координат и логотипов на рендерах DWG/PDF/DOCX.
* **URL не маскируются**, хотя [AiPrivacyShield.h:86](file:///c:/2_WORK/vproject/ai_core/src/core/AiPrivacyShield.h#L86) обещает это — регулярного выражения для URL в `maskTextInternal` нет.
* **Нет детекции секретов, координат и международных PII:** не ищутся API-ключи (`sk-`, `ghp_`, `AKIA`), JWT, PEM, пароли, внутренние IP, геодезические/GPS-координаты, SSN/EIN, VAT, IBAN, алфавитный SWIFT/BIC, номера карт без якоря (и нет проверки Луна), латинские/азиатские ФИО, КАПС-ФИО (`ИВАНОВ ИВАН ИВАНОВИЧ`), падежные формы фамилий, POSIX-пути и ключи JSON-объектов. В `kOrgForeignRe` пропущены `AG`, `PLC`, `SAS`, `S.r.l.` и др.
* **Опасный short-circuit:** если путь содержит `[CAD_1]` или `[FILE 1]`, `maskFilePathPreservingExtension` возвращает его **целиком без маскирования**; при пересечении с вложенным токеном сбрасывается весь внешний span `ОРГ`.
* **Хранение в открытом виде в Roaming `%APPDATA%`:** полные немаскированные сессии (`AiSessions`), база знаний и расписания лежат в plaintext в `AppDataLocation` (в корпоративном домене Windows уезжают на сервер перемещаемых профилей!). Папка `%TEMP%\VProject_AI\chat_media` **никогда не очищается**. В `AiArchiveIndex` SQLite WAL без `secure_delete=ON`. На не-Windows (или при сбое DPAPI) [protectSecret](file:///c:/2_WORK/vproject/ai_core/src/core/AiPrivacyShield.cpp#L1994) молча возвращает **открытый текст**.
* **Аудит-лог (`outbound_audit.jsonl`):** локальный файл, доступный пользователю на изменение/удаление, ротация 10 МБ, нет hash-chain / Windows Event Log / SIEM, не логируются разрешённые веб-запросы и `testConnection`.
* **Отдельные векторы:** клик по `file://` в Markdown-вьюере вызывает `ShellExecute` без проверки расширения/UNC; в Excel-ячейки можно записать `=WEBSERVICE(...)` / `=CMD|...`; в `AiLlmClient` разрешён plaintext `http://` и включены автоматические редиректы; ZDR-флаги передаются только для OpenRouter (и не выключают `prompt_caching`).

---

## 5. Завязка на ГОСТ / РФ, локализация и переносимость

### 5.1. Масштаб привязки в цифрах
* **6 577 строк с кириллицей** в 101 из 151 файла.
* Упоминания стандартов: `GOST/ГОСТ` — **615**, `СП/СНиП/ПП87/783` — **305**, `SPDS/СПДС` — **194**, `ESKD/ЕСКД` — **12**.
* **i18n:** `0` файлов `.ts`/`.qm`/`.po`/`.resx`, `0` вызовов `QTranslator`/`ResourceManager`, `1` вызов `QLocale` (`QLocale::c()`). В UI есть 1 628 вызовов `tr()`, но **95.3% (1 552) написаны по-русски**; в `src/core` — **0 `tr()`** при 1 831 кириллическом `QStringLiteral`. `AiTranscriptRenderer`, `AiDrawingMarkupModel` и `dwg_core` вообще не локализованы.
* **Остатки VProject:** **282** упоминания `vproject`/`vproj` в 44 файлах (**296** с учётом имён DB-view: 90 в `AiAgentToolSchemas.cpp`, 53 в `AiEvalEngine.cpp`, 23 в `AiChatSessionPane.cpp`), схемы `vproject://`, переменные `VPROJECT_AI_*`, пути `VProject_AI`, ключи `vproject_code`/`*_mismatch_with_vproject` и post-build копирование в `..\..\BUILDS`.
* **Привязка к Windows:** 597 маркеров в 57 файлах. На Linux/macOS проект **не соберётся и не заработает**: `.NET Framework 4.8` + GDI+, WinHTTP с заглушкой `"Unsupported platform"` в `AiLlmClient` и `AiWebTools`, пропущенный `#else` в [AiDwgEngine.cpp:328-333](file:///c:/2_WORK/vproject/ai_core/src/core/AiDwgEngine.cpp#L328-L333), `tar.exe` (GNU tar не распаковывает `.zip`), Win32 DPAPI, WinRT OCR (с приоритетом `ru*`), COM Office/AutoCAD.

### 5.2. Что конкретно мешает работе за пределами РФ
* **Промпты и роутинг:** [AiDomainGuide.cpp](file:///c:/2_WORK/vproject/ai_core/src/core/AiDomainGuide.cpp#L16) требует отвечать строго по-русски; автоактивация групп инструментов (`AiAgentService.cpp:484-508`) ищет только русские подстроки (английское *"draw a floor plan"* не подключит `dwg_edit`).
* **DLP и комплаенс:** уровни доверия жёстко заданы как `{Local, RussianCloud, ForeignCloud}` (152-ФЗ, нет EU/GDPR, US/FedRAMP или кастомных зон); плейсхолдеры кириллические (`[ОРГ_1]`, `[ФИО_1]`, из-за чего пришлось писать отдельный починитель омоглифов).
* **Провайдеры LLM:** 13 пресетов (есть OpenAI, Anthropic, Gemini, OpenRouter, DeepSeek, Qwen, GLM, Kimi, Ollama, vLLM, GigaChat, YandexGPT), но **нет Azure OpenAI, AWS Bedrock и Google Vertex AI** — ключевых для западного enterprise.
* **Веб-поиск и нормы:** жёсткие `kl=ru-ru`, `mkt=ru-RU`, `Accept-Language: ru-RU`, доменный список `docs.cntd.ru`/`consultant.ru`/`gge.ru`, 82 устаревших российских норматива и онлайн-проверка строго по `site:docs.cntd.ru`.
* **Единицы, бумага, кодировки, шрифты:**
  * Новые DWG, DOCX, BIM и отчёты — только метрические (в `AiEngineeringTools` **баг:** `hp` = метрическая 735.5 Вт вместо 745.7 Вт, `ton` = 1000 кг; нет `gpm`, `cfm`, `sqft`, `AWG`, `TR`, футов-дюймов `12'-6 1/2"`). Рассогласование напряжения: `380/220 В` в `AiEngineeringTools` vs `400/230 В` в `MepNetworkAnalyzer`.
  * Форматы бумаги: только ISO A4–A0 + кратные ГОСТ (в DOCX только A4/A3). US Letter помечается как «Нестандарт». Нет ANSI/ARCH.
  * Нет CJK и RTL/BiDi (ни в PDF-рендерере, ни в `TextMetrics`, ни в OOXML). Устаревшие кодировки — только `cp1251`.
  * Нет концепции проекции (первого vs третьего угла: ISO/ГОСТ vs ASME), слоёв ISO 13567 / AIA / ISO 19650, классификаторов Uniclass / OmniClass / MasterFormat / DIN 276 / IDS.

### 5.3. Карта сложности отвязки от ГОСТ (3 уровня)

```mermaid
flowchart LR
    Core["Уровень 1: Универсальное ядро\n(геометрия, R-tree, CSG, CAD-скрипт,\nOOXML-редактор, Excel, Math, IPC)"]
    Packs["Уровень 2: Декларативные пакеты\nStandardsPack + DlpPack\n(слои, форматы, единицы, нормы,\nтаблицы MEP, регуляции)"]
    Templates["Уровень 3: Шаблонные/плагинные движки\n(штампы DWT/DOCX, УГО-блоки,\ndeliverables, империал, .NET 8 + Skia)"]
    Core --> Packs --> Templates
```

* **Уровень 1 — уже универсально (достаточно локализовать строки):** `GeometryMath2D`, `RTree2D`, `SpatialIndexer`, `TopologyEngine`, `PolygonBoolean2D`, `ProceduralGeometry`, `DwgGeometryModifier`, `CadScriptInterpreter`, `DwgDiffer`, `ICanvas2D`, `SvgVectorCanvas`, `InteractiveSceneExporter`, `DocumentSessionCache`, `DwgServerHost`, `AiArchiveIndex`, `AiBridgeServer`, `AiSessionStore`, `AiSchedulerManager`, `AiWordProEngine`, `AiExcelProEngine` (уже пишет английские формулы `=SUM(...)` и без жёсткого `RUB`), парсер формул в `AiEngineeringTools`, протокольный слой `AiLlmClient`.
* **Уровень 2 — выносится в JSON-конфиги (`StandardsPack` / `DlpPack`):** `GostStandards` (слои по ролям, бумага, шкала масштабов, шрифты, размерные стили, штриховки), 82 нормы и реестр единиц в `AiEngineeringTools`, правила в `DwgAuditor`/`DwgDeepAuditor`/`DrawingQualityScorer`, таблицы в `MepNetworkAnalyzer`, колонки и словарь в `BoqTakeoffEngine`/`GostTableGenerator`, имена слоёв в 8 макрогенераторах и `IfcStepEngine`, профили проверок в `AiBimEngine`, локаль `AiWebTools`/`AiWindowsOcr`, `AiDomainGuide`, регулярки и зоны резидентности в `AiPrivacyShield` (плюс перевод плейсхолдеров на ASCII `[ORG_1]`, `[PERSON_1]`).
* **Уровень 3 — требует перепроектирования:**
  1. Шаблонный движок листов и штампов (DWT/DXF-блоки + DOCX-шаблоны с каноническими тегами `DOC_CODE`/`SHEET_NUM` вместо процедурных Форм 3–6 и кириллических `ШИФР`/`ИЗМ_1..4`).
  2. Подключаемые библиотеки УГО (`ISymbolProvider` / DWG-пакеты: GOST, IEC 60617, IEEE 315, ASME Y14.5).
  3. Стандарто-специфичные макросы (`DetailAndStructuralGenerator`, `SchematicGenerator` — ВРС, сварка ГОСТ 2.312 vs AWS, однолинейки).
  4. Выпуск томов (`AiDeliverableEngine` — ИУЛ 783/пр и ответы экспертизы ПП 87 выделить в плагин `ru-expertise-783` рядом с ISO 19650 CDE / Submittal).
  5. Единый `UnitContext` для имперской системы (архитектурные дроби, масштабы, ASME-размеры, 1st/3rd-angle).
  6. Контракт инструментов и eval-набор (совместимые алиасы вместо `build_gost_docx`/`gost_sheet`/`spds_grid`, разделение 40+ русских eval-кейсов на универсальные и пакетные).
  7. Кроссплатформенность (`.NET 8/9` + `SkiaSharp` + `HarfBuzz`, `QNetworkAccessManager`, `minizip-ng`/`libzip`, `QtKeychain`, перенос 1 552 `tr()` на английские исходники + `ru.ts`/`en.ts`).

---

## 6. Общая архитектура, рантайм и гигиена

1. **Нет headless-рантайма агента в `AiCore`:** `AiAgentService` — это только реестр 52 инструментов (плюс 3 скрытых legacy-инструмента) и `AiToolLoopGuard`. Весь агентный цикл, стриминг, Plan Mode, DLP-обёртка, компакция, кеш чтения и трекинг черновиков находятся внутри **`QWidget` [AiChatSessionPane.cpp](file:///c:/2_WORK/vproject/ai_core/src/ui/AiChatSessionPane.cpp) (11 196 строк)**. Из-за этого `AiEvalEngine` вынужден был написать **второй, дублирующий агентный цикл** (без DLP и компакции), а `AiSchedulerManager` не может выполнять расписания без открытого UI.
2. **Второй God-object:** [AiCadOfficeEngine.cpp](file:///c:/2_WORK/vproject/ai_core/src/core/AiCadOfficeEngine.cpp) (7 124 строки) смешивает ZIP I/O, Office COM, LibreOffice, чтение/OCR, Word/Excel-генерацию, legacy `accoreconsole`, парсинг экспертизы и VProject-хелперы.
3. **Качество схем и `AiAgentService`:**
   * [AiAgentToolSchemas.cpp](file:///c:/2_WORK/vproject/ai_core/src/core/AiAgentToolSchemas.cpp) — 119.6 КБ (~107.8 КБ компактного JSON ≈ **27–31K токенов**). Только 13/52 инструментов задают `required`, всего 9 `propEnum` на ~630 свойств, `0` с `strict: true`.
   * Параметр `scope` в `openAiToolDefinitions(compact, scope)` игнорируется (`Q_UNUSED(scope)`).
   * Экземплярные провайдеры `addToolProvider()` ломаются в static-хелперах (смотрят только `globalToolProviders()`).
   * `AiToolLoopGuard` сбрасывает счётчик ошибок при чередовании `A (err) → B (err) → A (err)`.
   * Параллельного выполнения инструментов и субагентов нет.
4. **Компакция контекста (`AiContextCompactor`):** оценивает схемы инструментов в **3 500 токенов** вместо реальных 15–31K; при сжатии **теряет hex-`handle` DWG, `GlobalId` IFC и `file_path`** (сохраняя только DB ID `plot_id`/`project_id`); обрезает вход на 110 000 символах **с конца** (выбрасывая самые свежие реплики перед точкой разреза).
5. **Состояние сопутствующих движков:** `AiExcelProEngine` — честный OOXML, но без полноценного вычислителя формул (пересчитывает только `SUM`); `AiBimEngine` — реальный read-only STEP-парсер без 3D-геометрии (игнорирует повороты `IfcAxis2Placement3D`, читает файл целиком до 250 МБ); `AiArchiveIndex` — только FTS5 без эмбеддингов/стеммера и с полным сканированием при 0 совпадениях.
6. **Тесты и гигиена:**
   * [tests/tst_AiCore.cpp](file:///c:/2_WORK/vproject/ai_core/tests/tst_AiCore.cpp) — всего **12** поверхностных smoke-тестов (основные тесты лежат снаружи в `..\qt\`). `DwgCoreSelfTests.cs` заметно сильнее (28 групп, 246 ассертов), но не подключён к CTest/CI. `AiEvalEngine` тоже не в CI.
   * В `ai_core` нет собственного `.gitignore`, нет `install()`/`export()` в `CMakeLists.txt`, лежат **18** сгенерированных `Makefile*`/`.qmake.stash` и **~365 МБ** артефактов сборки внутри дерева исходников.

---

## 7. Приоритизированный план действий

### Этап 1 — P0: Снять критические риски (1–2 недели)
* **Закрыть RCE и опасные обходы:** убрать `accoreconsole_path` из аргументов инструментов; выпилить или вынести `create_dwg_drawing` за жёсткое явное подтверждение; в `AiAgentService` разрешать вызов только инструментов из активной схемы; починить `isSafeReadOnlySql` (запретить `E'...'`/`U&'...'`, добавить опасные PG-функции, требовать `BEGIN READ ONLY` на хосте); перевести `manage_schedule` на `readOnly = false`.
* **Убить DLP-оракул:** никогда не размаскировать токены внутри `cad_script`, `lisp_or_script` и других инструментов, возвращающих вывод в LLM — держать токены в черновиках и подставлять реальные значения только на финальном шаге экспорта/сохранения, подтверждённом пользователем. Перейти на случайные 64-bit ID токенов и ASCII-теги (`[ORG_a3f9...]`).
* **Единый файловый sandbox:** централизованно проверять пути всех инструментов чтения/записи, запрещать `\\UNC` по умолчанию, расширить санитайзер на `export_report_xlsx`, `output_xlsx`, `output_png`, `output_revcloud_path`, `output_spec_dwg`, вычищать все входящие `_`-ключи на границе Chat/MCP/Eval.
* **Заменить PowerShell-распаковку ZIP** на встроенную C++-библиотеку (`minizip-ng` / `libzip`) с ZIP64, лимитами распаковки и защитой от symlink/ZIP-slip.
* **Починить быстрые критические баги:** удаление `outPath == srcPath` в `AiDwgEngine`; 50k-обрезку в `compare_document_versions`; пустые штампы ИУЛ (`cipher`/`object_name`/`with_frame`); пропавший `#else` в `AiDwgEngine.cpp:328`; потерю `cad_script` при непустом `operations`; 255-цветную таблицу ACI в `DwgRenderer`.

### Этап 2 — P1: Безопасность по умолчанию, Word/CAD стабильность и headless-рантайм (3–6 недель)
* **Безопасность:** безопасные дефолты (`Local`/явный выбор, DLP+Vision on, ZDR, веб-поиск opt-in); закрыть все дыры GPO (5 категорий DLP, прокси, `allowedBaseUrls`, веб, MCP, `Autonomous`); запускать `normalizeToolArguments` *до* проверок безопасности; починить fallback SearXNG → Wikimedia; убрать `ignoreSslErrors = true` у GigaChat (подложить корень Минцифры); запретить `http://` и авто-редиректы в `AiLlmClient`; провести `AiEvalEngine` через `prepareProtectedOutbound`; сохранять флаг конфиденциальности сессии; перенести сессии из Roaming `%APPDATA%` в Local + DPAPI fail-closed + очистка `chat_media`; добавить bearer-токен и `PIPE_REJECT_REMOTE_CLIENTS` в MCP.
* **Вынести `AiAgentRunner`** из `AiChatSessionPane.cpp` в `AiCore` (единый headless-цикл для UI, `AiEvalEngine` и `AiSchedulerManager`), починить `AiContextCompactor` (реальный размер схем + сохранение `handle`/`GlobalId`/`file_path`), разбить `AiCadOfficeEngine`.
* **Word:** стабильные `w14:paraId` и порядок чтения; атомарные батчи; правка `.docm`/`.dotx` и `review_word_document` по колонтитулам; LibreOffice `--convert-to docx` + `-env:UserInstallation`; полноценный diff (word-level + ячейки таблиц + redline DOCX) и `render_word_preview` с `start_page` + визуальный diff в `AiPlanReviewDialog`.
* **CAD:** заменить `CadScriptInterpreter` на настоящий sandboxed JS (например, **Jint** под .NET 8 с лимитами памяти/времени/шагов); убрать миллиметровые константы в пользу `UnitContext`; синхронизировать схемы (добавить `stretch`/`offset`/`clip`/`match_properties`, `required`, `propEnum`); дать LLM инструмент OSNAP и не включать `dwg_edit` автоматически на read-only прикрепление `.dwg`.

### Этап 3 — P2: Международный продукт и масштабирование (2–3+ месяца)
* **Пакеты стандартов и DLP:** ввести `StandardsPack` (`gost-spds`, `iso-19650`, `asme-aia`, `din-eurocode`) и `DlpPack` (`ru-152fz`, `eu-gdpr`, `us-ccpa`, `global`), перевести штампы на шаблоны DWT/DOCX с каноническими тегами, вынести `AiDeliverableEngine` в подключаемый модуль, добавить Azure OpenAI / Bedrock / Vertex AI.
* **Кроссплатформенность и рендер:** мигрировать `dwg_core` на **`.NET 8/9` + `SkiaSharp` + `HarfBuzz`** (плюс сабсеттинг шрифтов, CJK/RTL, CTB, SHX), реализовать `QNetworkAccessManager` в `AiLlmClient`/`AiWebTools`, `QtKeychain` вместо DPAPI-заглушки.
* **Продвинутая DLP и Vision:** векторное/OCR-ретуширование штампов, подписей и координат на чертежах (или гибридный роутинг Vision → локальная VLM), URL/секреты/координаты/международные PII (лёгкий локальный ONNX NER), SIEM / Windows Event Log с hash-chain.
* **Word на уровне универсального движка:** рассмотреть вынос OOXML-операций в OpenXML SDK sidecar (рядом с `AiDwgCore`) или строгий ECMA-376 валидатор, чтобы закрыть стили, `numbering.xml`, колонтитулы, вложенные таблицы, сноски, формулы OMML, слияние документов и accept/reject правок без хрупкого ручного XML.
