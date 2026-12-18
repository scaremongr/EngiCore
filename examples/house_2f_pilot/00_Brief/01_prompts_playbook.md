# Плейбук промптов для проектирования дома в `AiEngineer`

Ниже — готовые промпты для **6 последовательных коротких чатов** актуального конвейера **Project Twin → Детерминированный 2D DWG → OpenBIM IFC4 / 3D Vision / 2D-нарезка → Каскадное обновление → Excel / Word / PDF-альбом**.
Перед запуском убедитесь, что:
1. В рабочей папке `00_Brief/project_twin.json` является рабочей копией эталонного двойника [`project_twin.example.json`](project_twin.example.json) (машинночитаемого источника правды Building IR v1, синхронизированного с [`00_house_passport.md`](00_house_passport.md)).
2. К диалогу прикреплена папка проекта `examples/house_2f_pilot` — при прикреплении `AiEngineer` автоматически подгружает компактный дайджест `Project Twin` и включает индикатор статуса синхронизации `check_project_sync` в панели чата и строке состояния. Новый чат очищает лишнюю историю токенов, а единой памятью остаются `project_twin.json` и `00_house_passport.md`.

---

## Чат 1 · Раздел АР — План 1-го этажа (`AR_01_Plan_1F.dwg`)

> **Цель:** провалидировать цифровой двойник (`validate_project_twin`) и построить детерминированный план 1-го этажа (`build_dwg_from_twin`) строго в координационных осях `1–4` / `А–В` без конфликтов открывания дверей и внутренних размерных цепей.

```text
Изучи цифровой двойник дома 00_Brief/project_twin.json (при отсутствии скопируй из 00_Brief/project_twin.example.json) и при необходимости сверься с 00_Brief/00_house_passport.md.
1. Вызови validate_project_twin(file_path="00_Brief/project_twin.json") и убедись, что ok=true (0 ошибок, 0 предупреждений door_swing_conflict).
2. Вызови build_dwg_from_twin(
   file_path="00_Brief/project_twin.json",
   level="L1",
   discipline="AR",
   sheet_format="A2",
   landscape=true,
   sheet_code="2026-ИЖС-01-АР",
   sheet_number="1",
   title="План 1-го этажа на отм. 0.000",
   fail_on_clearance_clash=true,
   also_render_preview=true,
   output_path="01_AR/AR_01_Plan_1F.dwg"
).
Ожидаемый детерминированный результат на слоях IR_*:
- Координационные оси 1 (0), 2 (4200), 3 (7200), 4 (10200) и А (0), Б (4200), В (9000) с наружными 2-ярусными размерными цепочками шагов и габарита 10200×9000 мм (без внутренних размерных цепей).
- Стены WT_EXT_400 / WT_INT_250 / WT_PART_120 с окнами ОК-1/ОК-2/ОК-3, дверями ДН-1/ДВ-1 с зонами открывания 90° без пересечений (clearance_clashes_count == 0).
- Лестничная шахта X=4325..7075, Y=4325..8800, инженерная шахта X=7260..7860, Y=4325..4925, помещения 101–106 с экспликацией на листе А2 и щит ЩР-1.
Проверь рендер и quality_report: при quality_report.score >= 85 и paper_space_collisions == 0 фиксируй результат; для сдвига/переименования марок без пересборки геометрии используй 00_Brief/sheet_overrides.json.
```

---

## Чат 2 · Раздел АР — План 2-го этажа (`AR_02_Plan_2F.dwg`)

> **Цель:** детерминированно спроецировать 2-й этаж (`build_dwg_from_twin` для `level="L2"`) в тех же осях `1–4` / `А–В`, проверить совпадение сквозных шахт и межчертежную координацию.

```text
Проверь 00_Brief/project_twin.json и построй детерминированный план 2-го этажа на отметке +3.100:
1. Вызови build_dwg_from_twin(
   file_path="00_Brief/project_twin.json",
   level="L2",
   discipline="AR",
   sheet_format="A2",
   landscape=true,
   sheet_code="2026-ИЖС-01-АР",
   sheet_number="2",
   title="План 2-го этажа на отм. +3.100",
   fail_on_clearance_clash=true,
   also_render_preview=true,
   output_path="01_AR/AR_02_Plan_2F.dwg"
).
2. Убедись в совпадении с 1-м этажом (01_AR/AR_01_Plan_1F.dwg):
   - Строго те же координационные оси 1–4 (0..10200) и А–В (0..9000).
   - Сквозной лестничный проём в границах X=4325..7075, Y=4325..8800 и мокрая инженерная шахта X=7260..7860, Y=4325..4925.
   - Помещения 201–206 (Холл, Спальни 1–3, Гардероб, Ванная строго над мокрой зоной 1-го этажа) и экспликация помещений на листе А2.
3. Проверь quality_report.score >= 85 и paper_space_collisions == 0, а затем сверь совпадение осей и шаблона через coordinate_project_drawings и статус check_project_sync.
```

---

## Чат 3 · Раздел АР — Разрез 1-1, фасады и OpenBIM IFC4 (`AR_03_Section_Facades.dwg` + `House_2F_BIM.ifc`)

> **Цель:** сгенерировать пакет 2D-разрезов и 4 фасадов (`project_2d_elevations_and_sections`), собрать OpenBIM IFC4 модель (`build_ifc_from_twin`), пройти входной контроль МГЭ/СП 333 (`audit_ifc_model`), выполнить 3D Vision-осмотр (`render_ifc_views`) и контрольную 2D-нарезку из IFC (`slice_ifc_to_dwg`).

```text
Выполни многовидовую 2D-проекцию и 3D OpenBIM-сборку строго по 00_Brief/project_twin.json:
1. Вызови project_2d_elevations_and_sections(
   file_path="00_Brief/project_twin.json",
   output_path="01_AR/AR_03_Section_Facades.dwg",
   layout_mode="multi_sheet",
   sheet_code="2026-ИЖС-01-АР",
   section_axis="y",
   section_name="1-1",
   also_render_preview=true
) — получи 5 листов Paper Space (Разрез 1-1 и фасады Юг/Север/Запад/Восток с отметками -0.450, 0.000, +3.100, +6.200 и коньком +8.700 при уклоне 28°). Проверь quality_report.score >= 85 и paper_space_collisions == 0.
2. Вызови build_ifc_from_twin(
   file_path="00_Brief/project_twin.json",
   output_path="01_AR/House_2F_BIM.ifc",
   schema="IFC4",
   run_audit=true
) и проверь входной контроль через audit_ifc_model(file_path="01_AR/House_2F_BIM.ifc", expected_code="2026-ИЖС-01") — целевой результат: traffic_light="green", mge_ready=true, error_count=0.
3. Вызови render_ifc_views(
   file_path="01_AR/House_2F_BIM.ifc",
   views=["iso_sw", "section_z", "south", "east"]
) для мультиракурсной 3D Vision-проверки (карточку .ifc можно также открыть во встроенном 3D-просмотрщике).
4. Проверь 2D-нарезку 3D IFC-модели в DWG вызовом slice_ifc_to_dwg(
   file_path="01_AR/House_2F_BIM.ifc",
   storey="1-й этаж",
   views=["plan", "section", "facade_south"],
   output_path="01_AR/AR_03_IFC_Slice_Check.dwg",
   also_render_preview=true
).
```

---

## Чат 4 · Раздел КР — Фундамент и стропильная система (`KR_01_Foundation_and_Truss.dwg`)

> **Цель:** взять единую сетку осей из двойника (`build_dwg_from_twin`) и дополнить рабочими схемами КР на пользовательских слоях `USER_KR_*` (совместимых с недеструктивным каскадным обновлением `IR_*`).

```text
Прочитай разделы 2, 4 и 7 (КР) в 00_Brief/00_house_passport.md и 00_Brief/project_twin.json.
1. Построй базовую подоснову осей и несущих стен из двойника через build_dwg_from_twin(
   file_path="00_Brief/project_twin.json",
   level="L1",
   discipline="KR",
   sheet_format="A3",
   landscape=true,
   sheet_code="2026-ИЖС-01-КР",
   also_render_preview=false,
   output_path="02_KR/KR_01_Foundation_and_Truss.dwg"
).
2. Через modify_dwg_geometry (в слоях USER_KR_*, не затрагивая управляемые слои IR_*) оформи два листа Paper Space (А3 альбомный):
   - Лист 1: Схема монолитного ленточно-плитного фундамента под осями 1–4 и А–В (ширина ленты 500 мм, подошва -1.500, верх цоколя -0.100, бетон B25 W6 F150, армирование Ø12 А500С) и спецификация материалов.
   - Лист 2: Схема двускатной стропильной фермы пролётом 9000 мм (свесы 600 мм, уклон 28°, конёк +8.700 от земли / высота фермы 2500 мм над +6.200) с узлами и ведомостью расхода стали/древесины.
3. Запусти render_dwg_preview и coordinate_project_drawings на [01_AR/AR_01_Plan_1F.dwg, 02_KR/KR_01_Foundation_and_Truss.dwg], затем сверь статус в check_project_sync.
```

---

## Чат 5 · Раздел ЭОМ поверх XRef АР и каскадное обновление (`EOM_01_Plan_and_Schematic.dwg` + `propagate_project_changes`)

> **Цель:** подключить АР как XRef, выполнить расчёт токов и однолинейную схему ЩР-1, а также отработать контролируемое каскадное обновление двойника (`propagate_project_changes`) с сохранением пользовательских слоёв.

```text
Прочитай раздел 7 (ЭОМ) в 00_Brief/00_house_passport.md и узлы mep в 00_Brief/project_twin.json.
1. Проверь через engineering_calc рабочие токи всех 6 групп ЩР-1 (Гр.1–Гр.6, ввод 400/230 В, cos φ = 0.92).
2. Создай 03_MEP/EOM_01_Plan_and_Schematic.dwg с двумя листами А3 (шифр «2026-ИЖС-01-ЭОМ») в пользовательских слоях USER_EOM_*:
   - На Модельном пространстве подключи 01_AR/AR_01_Plan_1F.dwg как внешнюю ссылку (attach_xref с приглушением подосновы), размести ЩР-1 у оси 2 (X=4350, Y=2350), светильники и розеточные группы с трассами и атрибутами блоков.
   - На втором листе построй однолинейную расчётную схему ЩР-1 (ввод 400 В 5×10, АВ и АВДТ по Гр.1–Гр.6) и таблицу нагрузок.
3. Запусти coordinate_project_drawings на [01_AR/AR_01_Plan_1F.dwg, 03_MEP/EOM_01_Plan_and_Schematic.dwg].
4. При изменении геометрии/параметров в 00_Brief/project_twin.json выполняй обновление строго каскадом:
   - check_project_sync / diff_project_twin — выявление устаревших артефактов;
   - propagate_project_changes(file_path="00_Brief/project_twin.json", dry_run=true) — план каскада;
   - propagate_project_changes(file_path="00_Brief/project_twin.json", apply=true) (или stage_only=true в Режиме плана) — пересборка IR_* слоёв, XLSX ВОР и DOCX ПЗ с сохранением ручных слоёв USER_* и обновлением SHA-256 штампов в project_twin.json.
```

---

## Чат 6 · Документация (Excel + Word), проверка синхронизации и PDF-альбом (`publish_dwg_album` + `merge_pdf_files`)

> **Цель:** выпустить ВОР (Excel), пояснительную записку (Word), подтвердить статус `IN_SYNC` через `check_project_sync`, опубликовать постраничные PDF (`publish_dwg_album`) и сшить единый том (`merge_pdf_files`).

```text
Собери итоговый комплект по проекту 2026-ИЖС-01 (опираясь на 00_Brief/project_twin.json, 00_Brief/00_house_passport.md, 01_AR/, 02_KR/, 03_MEP/):
1. Сними ведомости объёмов работ через extract_dwg_boq (по созданным DWG) и extract_ifc_boq (по 01_AR/House_2F_BIM.ifc).
2. Построй 04_Docs/BOQ_House_2F.xlsx (build_excel_pro): сводная ВОР и таблица нагрузок ЭОМ с живыми формулами =SUM(...), НДС 20% и проверкой через audit_excel_formulas.
3. Сформируй 04_Docs/PZ_House_2F.docx (build_gost_docx): пояснительная записка по ГОСТ Р 21.101-2020 с экспликацией помещений, конструктивными решениями и нагрузками ЭОМ/ОВ.
4. Выполни сквозной контроль:
   - audit_project_consistency (шифр 2026-ИЖС-01, площади, нагрузки);
   - audit_ifc_model (по 01_AR/House_2F_BIM.ifc, целевой статус green / mge_ready=true);
   - check_project_sync(folder_path=".", include_cascade_plan=true) — подтверди статус IN_SYNC (stale_count == 0, missing_count == 0).
5. Опубликуй все листы DWG в 05_PDF/pages/ через publish_dwg_album(output_mode="per_layout", respect_plot_settings=true) и проверь форматы страниц.
6. Сшей итоговый разноформатный том 05_PDF/2026-IJS-01_Full_Album.pdf через merge_pdf_files (с кликабельными закладками /Outlines и сохранением листов А2/А3/А4).
Выдай итоговый отчёт ГИПа с результатами проверок quality_report, audit_ifc_model, audit_excel_formulas и check_project_sync.
```
