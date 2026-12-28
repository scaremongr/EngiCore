# Независимая проверка движков, декабрь 2026

Правильные значения взяты из ручного расчёта, норм, документации и сторонних программ, а не из самого AiCore.
Проверка шла в два шага: сначала тесты показали дефекты, потом дефекты исправлялись в ветке `goal/v1.1-correctness`. Сейчас все
проверки проходят. Что осталось неисправленным и что не проверялось, написано в отчётах и в
[журнале работ](../GOAL_V1_1_CORRECTNESS.md).

| Область | Отчёт | Тест | Падало при первой проверке |
| --- | --- | --- | ---: |
| Расчёты | [CALC.md](CALC.md) | `tst_AuditCalc.cpp` | 51 |
| Excel | [EXCEL.md](EXCEL.md) | `tst_AuditExcel.cpp` | 61 |
| IFC | [IFC.md](IFC.md) | `tst_AuditIfc.cpp` | 55 |
| STEP и 3D | [STEP_3D.md](STEP_3D.md) | `tst_AuditStep.cpp` | 37 |
| Работа с разными моделями | [MODELS.md](MODELS.md) | `tst_AuditModels.cpp` | 31 |
| Word | [WORD.md](WORD.md) | `tst_AuditWord.cpp` | 113 |
| Чертежи: построение, правка, объёмы | [DRAWING.md](DRAWING.md) | `tst_AuditDraw.cpp` | 70 |
| Безопасность | [SAFETY.md](SAFETY.md) | `tst_AuditSafety.cpp` | 60 |
| Публичные DWG/DXF | [DWG_CORPUS.md](DWG_CORPUS.md) | `tests/independent/corpus/run_corpus.py` | 16 дефектов без QTest |
| PDF | [PDF.md](PDF.md) | `tst_AuditPdf.cpp` | 31 |
| Модель проекта (двойник) | [TWIN.md](TWIN.md) | `tst_AuditTwin.cpp` | 64 |
| Сверка документов и реестр замечаний | [RECON.md](RECON.md) | `tst_AuditRecon.cpp` | 75 |
| Повреждённые и враждебные файлы | [ROBUST.md](ROBUST.md) | `tst_AuditRobust.cpp` | 24 |
| Задачи пользователя целиком | [SCENARIO.md](SCENARIO.md) | `tst_AuditScenario.cpp` | 87 строк из 180 |
| Готовые листы: ГОСТ, СПДС, ЕСКД | [SHEETS.md](SHEETS.md) | `tst_AuditSheets.cpp` | 31 из 41 |
| Интерфейс | [UI.md](UI.md) | `tst_AuditUi.cpp` | 26 из 35 |
| Рамы, допуски, сети, дерево электроснабжения | [SOLVERS.md](SOLVERS.md) | `tst_AuditSolvers.cpp` | 185 из 265 |

## Запуск

В Linux или WSL, после обычной сборки (`tools/verify_linux.sh --all` или `--fast`):

```bash
bash ./tools/verify_linux.sh --audit            # все проверки
bash ./tools/verify_linux.sh --audit Calc       # одна
```

Настройки и сеансы того, кто запускает, проверки не трогают. Журналы лежат в `artifacts/verify/audit_<имя>_linux.txt`.
Сборка в другом месте задаётся переменной `AUDIT_HOME` (внутри `src` и `build`) для `tests/independent/engines/run_audit.sh`.

Для `Scenario` и `Ui` нужен Python с пакетами openpyxl, python-docx, ezdxf, pymupdf, pypdf, reportlab, ifcopenshell и pillow.
Путь к нему задают `AUDIT_PYTHON` и `AUDIT_PYTHON_DXF` (можно один и тот же). `Scenario` идёт 5–6 минут, остальные быстрее.
В `verify_linux.sh --all`, в `verify.ps1` и в CI эти проверки не входят.

Отчёты сохранены в исходном виде, большая часть на английском. Пункты с пометкой suspected не воспроизводились.

## Порядок исправлений (исторический, работа закончена)

1. **Неверное число без предупреждения в частых операциях.** Расчёты C3, C7-C12, C19. Excel R1, X1-X4, M1-M10. IFC I1, I2, I6.
2. **Честный отказ вместо пропуска.** Пропущенные элементы, оборванные файлы и обрезанные ответы моделей: IFC I3, I8, I9, I13, I20;
   STEP S3-S7, S10; модели M1-M3.
3. **Экспорт.** STEP S12, IFC I15, I16, I22, I23. DWG в PDF: пункты 1 и 9 вместе, затем 3-8.
4. **Универсальность по моделям.** M4-M18.
5. **Аварийные завершения и зависания.** Расчёты C1, C2; Excel J1, J2; IFC I21; STEP S11.
6. Остальное.

Пункт 2 отчёта DWG_CORPUS (`example-r14.dxf`) перед правкой перепроверить: чтение коротких DXF менялось в ветке 1.0.1 позже.
