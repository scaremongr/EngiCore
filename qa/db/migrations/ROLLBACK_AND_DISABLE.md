# W7 · План отключения и отката централизованной телеметрии (Миграции A и B)

Документ регламентирует безопасное отключение отправки телеметрии и откат приложения **без автоматического `DROP TABLE` и без потери собранных данных** (см. `docs/specs/W7_RUNTIME_TELEMETRY.md` §4 и §8).

## 1. Быстрое отключение без изменения схемы БД (рекомендуемый путь)

1. **На стороне хоста VProject (клиент / политика):**
   - Снять разрешающую настройку централизованной отправки телеметрии (перевести в локальный режим).
   - Отправка в PostgreSQL немедленно прекращается, неотправленная очередь соответствующего контекста сбрасывается; локальный Flight Recorder (JSONL) и аудит ИБ (`v_ai_audit_log`) продолжают работать штатно.
2. **На стороне PostgreSQL (при необходимости заблокировать приём централизованно):**
   Отозвать право `EXECUTE` у роли отправителя (пример для роли `<sender_role>`), не удаляя таблицы и не затрагивая права чтения/аудита:
   ```sql
   REVOKE EXECUTE ON FUNCTION public.fn_ai_ingest_runtime_anomaly_v1(
       uuid, smallint, smallint, timestamptz, timestamptz,
       varchar, varchar, varchar, varchar, varchar, varchar, varchar,
       varchar, varchar, uuid, uuid, uuid, uuid,
       varchar, smallint, varchar, varchar, varchar, varchar,
       varchar, varchar, char, integer, bigint, bigint, bigint, jsonb
   ) FROM <sender_role>;

   REVOKE EXECUTE ON FUNCTION public.fn_ai_ingest_runtime_metrics_v1(
       smallint, uuid, jsonb
   ) FROM <sender_role>;
   ```
   При отказе прав клиент прекращает повторы до обновления конфигурации/соединения (`TEL-10..11`).

## 2. Откат версии приложения (VProject / AiCore)

- При откате бинарников на предыдущую версию **НЕ выполнять `DROP TABLE` / `DROP VIEW` / `DROP FUNCTION` автоматически**.
- Таблицы `public.ai_runtime_anomalies`, `public.ai_runtime_metrics_daily`, `public.ai_runtime_metrics_batches` и их проекции полностью изолированы от существующих таблиц VProject и от `ai_audit_log` / `v_ai_audit_log`.
- Миграция A работает автономно без Миграции B; отключение или отсутствие Миграции B не нарушает работу Миграции A.

## 3. Регламентное удаление устаревших данных (только вручную / по отдельному регламенту)

- Автоматическая очистка рабочей БД в разработке не включается.
- Рекомендуемые сроки хранения: **90 дней** для `ai_runtime_anomalies` (отсчёт по серверному `created_at`), **12 месяцев** для `ai_runtime_metrics_daily` (`bucket_date`), **>= 7 дней** для квитанций `ai_runtime_metrics_batches` (`received_at`).
- Удаление выполняется ролью владельца пакетами ограниченного размера после проверки границы на копии БД и с протоколированием числа удалённых строк:
  ```sql
  -- Пример пакетного удаления (выполнять после проверки границы SELECT count(*)):
  WITH batch AS (
      SELECT id FROM public.ai_runtime_anomalies
       WHERE created_at < now() - interval '90 days'
       ORDER BY created_at, id
       LIMIT 5000
  )
  DELETE FROM public.ai_runtime_anomalies a
   USING batch b
   WHERE a.id = b.id;
  ```

## 4. Полный демонтаж (только по отдельному явному решению администратора БД)

Выполняется вручную после архивного дампа (`pg_dump -t public.ai_runtime_anomalies -t public.ai_runtime_metrics_daily`):
```sql
-- НЕ включать в автоматические скрипты отката!
DROP VIEW IF EXISTS public.v_ai_runtime_metrics_daily;
DROP FUNCTION IF EXISTS public.fn_ai_ingest_runtime_metrics_v1(smallint, uuid, jsonb);
DROP TABLE IF EXISTS public.ai_runtime_metrics_batches;
DROP TABLE IF EXISTS public.ai_runtime_metrics_daily;

DROP VIEW IF EXISTS public.v_ai_runtime_anomalies_export;
DROP VIEW IF EXISTS public.v_ai_runtime_anomalies;
DROP FUNCTION IF EXISTS public.fn_ai_ingest_runtime_anomaly_v1(
    uuid, smallint, smallint, timestamptz, timestamptz,
    varchar, varchar, varchar, varchar, varchar, varchar, varchar,
    varchar, varchar, uuid, uuid, uuid, uuid,
    varchar, smallint, varchar, varchar, varchar, varchar,
    varchar, varchar, char, integer, bigint, bigint, bigint, jsonb
);
DROP TABLE IF EXISTS public.ai_runtime_anomalies;
DROP FUNCTION IF EXISTS public.fn_ai_validate_runtime_anomaly_details_v1(text, jsonb);
DROP FUNCTION IF EXISTS public.fn_ai_compute_runtime_fingerprint_v1(
    smallint, text, text, text, text, text, text, text
);
```
