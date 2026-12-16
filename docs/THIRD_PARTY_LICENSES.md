# Сторонние компоненты и лицензии (AiCore)

| Компонент | Назначение | Лицензия | Поставка и примечания |
|---|---|---|---|
| **Qt 6 (Core, Gui, Widgets, Network, Sql, Xml, Pdf)** | Ядро C++/Qt, XML, PDF-просмотр, UI-оболочка | LGPLv3 / Commercial (по лицензии проекта Qt 6.10.1) | Динамическая линковка (`.dll`), плагин `platforms/qwindows.dll` / `qoffscreen.dll` |
| **ACadSharp 3.8.67** *(в составе `AiDwgCore`)* | Автономное чтение/запись/аудит DWG и DXF без AutoCAD | MIT | Упакован в подкаталог `bin/AiDwgCore/` рядом с бинарником (`dwg_core/AiDwgCore.csproj`) |
| **Newtonsoft.Json 13.0.3** *(в составе `AiDwgCore`)* | Разбор и сериализация JSON-контрактов в `AiDwgCore` | MIT | Упакован в `bin/AiDwgCore/` (`dwg_core/AiDwgCore.csproj`) |
| **PdfPig 0.1.9** *(в составе `AiDwgCore`)* | Разбор векторного PDF при конвертации PDF→DWG в `AiDwgCore` | Apache-2.0 | Упакован в `bin/AiDwgCore/` (`dwg_core/AiDwgCore.csproj`) |
| **.NET Framework 4.8** | Среда выполнения отдельного процесса `AiDwgCore.exe` | Компонент ОС Windows (Microsoft .NET EULA) | Предустановлен в Windows 10/11 |
| **Собственный ZIP/DEFLATE-читатель (`AiOoxmlArchive`)** | Чтение и упаковка DOCX/XLSX без `tar.exe` и PowerShell (A07) | Собственный код AiCore | Реализация RFC 1951 / PKZIP на C++20 в `src/core/AiOoxmlArchive.cpp` (0 сторонних архиваторов) |
| **Visual C++ Redistributable (VS 2022 x64)** | Системная библиотека времени выполнения C++20 | Microsoft Visual C++ Redistributable EULA | Стандартный пакет `vc_redist.x64.exe` на Windows |
