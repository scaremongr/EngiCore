# CAD · журнал feature/cad

Рабочая папка `C:\2_WORK\AiCore-CAD`. База локальной main — `62c2422` (A07). **CAD01 в работе**. Заняты Builder/DwgGeometryModifier.cs и локальные Tests, минимальная регистрация в AiDwgCore.csproj и DwgCoreSelfTests.cs. C++, схемы, Program, B01 и общая очередь остаются у основного потока.

## Исходный срез

`powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode Cad -PackageSource "$env:USERPROFILE\.nuget\packages"` — 30 групп, ошибок и пропусков нет. TEMP и TMP процесса направлены в artifacts/cad-temp этого дерева. Все примеры синтетические.

- В отличие от исторического аудита §3, A01 уже использует OwnedDwgOutputTarget и отдельный путь для записи. A06 проверяет границу входов. Сохранить обе гарантии. При мутации DocumentSessionCache читает заново с увеличением CacheMisses, поэтому проверять пакет до загрузки.
- Подтверждены пропуск неизвестного action в switch и потеря элементов через OfType. M29 покрывает успешные stretch, offset, clip_to_polygon и match_properties, схема их не перечисляет. Первый шаг — тест отказа через DispatchWithCache, затем проверка всего пакета.
- ACadSharp 3.8.67, собственный CadScriptInterpreter, GDI+, PDF/SVG. Смена движков требует отдельных экспериментов. Общие F01/B01 отсутствуют в базе. CAD02 ждёт INT01, CAD03 — CAD02 и F02, CAD04 — CAD01/F04/SDK04, CAD06 — CAD02/F05. Пока доступны независимые исправления и тестовые сцены.
