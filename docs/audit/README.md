# Независимая проверка движков, декабрь 2026

Проверялся коммит `46a4b43` (ветка `goal/v1.0.1-stabilization` до переписывания истории). Правильные значения взяты
из ручного расчёта, норм, документации и сторонних программ, а не из самого AiCore. Код продукта не менялся.

| Область | Отчёт | Тест | Падает тестов |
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

Тесты лежат в `tests/independent/engines`, запуск в Linux или WSL: `run_audit.sh <Calc|Excel|Ifc|Step|Models|Word|Pdf|Draw|Safety|Twin|Recon|Robust|Scenario|Sheets>`. Нужна готовая
сборка AiCore, её каталог задаёт `AUDIT_HOME` (внутри `src` и `build`). Тесты падают намеренно и не включены в общий
`CMakeLists.txt`. При исправлении дефекта соответствующий тест переносится в основной набор.

Отчёты сохранены в исходном виде, на английском. Пункты с пометкой suspected не воспроизводились.

## Порядок исправлений

1. **Неверное число без предупреждения в частых операциях.** Расчёты C3, C7-C12, C19. Excel R1, X1-X4, M1-M10. IFC I1, I2, I6.
2. **Честный отказ вместо пропуска.** Пропущенные элементы, оборванные файлы и обрезанные ответы моделей: IFC I3, I8, I9, I13, I20;
   STEP S3-S7, S10; модели M1-M3.
3. **Экспорт.** STEP S12, IFC I15, I16, I22, I23. DWG в PDF: пункты 1 и 9 вместе, затем 3-8.
4. **Универсальность по моделям.** M4-M18.
5. **Аварийные завершения и зависания.** Расчёты C1, C2; Excel J1, J2; IFC I21; STEP S11.
6. Остальное.

Пункт 2 отчёта DWG_CORPUS (`example-r14.dxf`) перед правкой перепроверить: чтение коротких DXF менялось в ветке 1.0.1 позже.
