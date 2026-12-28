-- =============================================================================
-- W7-5-04 · Migration B: Daily Runtime Metrics & Batch Receipt Journal v1 (PG 12+)
-- Contract: docs/specs/W7_RUNTIME_TELEMETRY.md §7, qa/contracts/
--
-- Independent of Migration A (Migration A works without Migration B).
-- Idempotent & safe to re-run; never drops tables or data; never touches audit.
-- =============================================================================

BEGIN;

-- -----------------------------------------------------------------------------
-- 1. Daily aggregated metrics table (no session_id / installation_id in key)
--    Histogram upper bounds: [100, 350, 600, 1000, 5000, 15000, +inf) ms
--    Boundary value goes to the next bucket (e.g. 100ms -> hist_b1_lt350).
-- -----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS public.ai_runtime_metrics_daily (
    id                bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    bucket_date       date NOT NULL,
    build_id          varchar(64) NOT NULL,
    aicore_build_id   varchar(64) NOT NULL,
    dwg_build_id      varchar(64) NOT NULL,
    app_version       varchar(48) NOT NULL,
    aicore_version    varchar(48) NOT NULL,
    dwg_core_version  varchar(48) NOT NULL,
    qt_version        varchar(48) NOT NULL,
    environment       varchar(12) NOT NULL,
    host_kind         varchar(16) NOT NULL,
    runner_type       varchar(32) NOT NULL,
    execution_mode    varchar(32) NOT NULL,
    provider_type     varchar(32) NOT NULL,
    tool_name         varchar(96) NOT NULL,
    unit              varchar(24) NOT NULL,
    completed         bigint NOT NULL DEFAULT 0,
    succeeded         bigint NOT NULL DEFAULT 0,
    technical_failed  bigint NOT NULL DEFAULT 0,
    cancelled         bigint NOT NULL DEFAULT 0,
    denied            bigint NOT NULL DEFAULT 0,
    unknown           bigint NOT NULL DEFAULT 0,
    timed_count       bigint NOT NULL DEFAULT 0,
    total_duration_ms bigint NOT NULL DEFAULT 0,
    max_duration_ms   bigint NOT NULL DEFAULT 0,
    hist_b0_lt100     bigint NOT NULL DEFAULT 0,
    hist_b1_lt350     bigint NOT NULL DEFAULT 0,
    hist_b2_lt600     bigint NOT NULL DEFAULT 0,
    hist_b3_lt1000    bigint NOT NULL DEFAULT 0,
    hist_b4_lt5000    bigint NOT NULL DEFAULT 0,
    hist_b5_lt15000   bigint NOT NULL DEFAULT 0,
    hist_b6_ge15000   bigint NOT NULL DEFAULT 0,
    observed_ms       bigint NOT NULL DEFAULT 0,
    stalls            bigint NOT NULL DEFAULT 0,
    eligible          bigint NOT NULL DEFAULT 0,
    dropped           bigint NOT NULL DEFAULT 0,
    updated_at        timestamptz NOT NULL DEFAULT now(),

    CONSTRAINT uq_ai_rmd_key UNIQUE (
        bucket_date,
        build_id, aicore_build_id, dwg_build_id,
        app_version, aicore_version, dwg_core_version, qt_version,
        environment, host_kind,
        runner_type, execution_mode, provider_type, tool_name, unit
    ),
    CONSTRAINT chk_ai_rmd_build_nonempty CHECK (
        length(btrim(build_id)) > 0
        AND length(btrim(aicore_build_id)) > 0
        AND length(btrim(dwg_build_id)) > 0
        AND length(btrim(app_version)) > 0
        AND length(btrim(aicore_version)) > 0
        AND length(btrim(dwg_core_version)) > 0
        AND length(btrim(qt_version)) > 0
    ),
    CONSTRAINT chk_ai_rmd_environment    CHECK (environment IN ('prod', 'pilot', 'test')),
    CONSTRAINT chk_ai_rmd_host_kind      CHECK (host_kind IN ('vproject', 'standalone')),
    CONSTRAINT chk_ai_rmd_runner_type    CHECK (runner_type IN (
        'agent_runner', 'legacy_chat', 'parallel_read', 'plan_staging',
        'cli_check', 'unknown', 'not_used'
    )),
    CONSTRAINT chk_ai_rmd_execution_mode CHECK (execution_mode IN (
        'interactive', 'batch', 'replay', 'headless', 'unknown', 'not_used'
    )),
    CONSTRAINT chk_ai_rmd_provider_type  CHECK (provider_type IN (
        'openai_compat', 'anthropic', 'gemini', 'ollama',
        'cli_subscription', 'local_replay', 'unknown', 'not_used'
    )),
    CONSTRAINT chk_ai_rmd_tool_name      CHECK (tool_name ~ '^[a-z0-9_.-]+$'),
    CONSTRAINT chk_ai_rmd_unit           CHECK (unit IN (
        'tool_attempt', 'turn', 'model_request', 'admission', 'gui_observation', 'delivery'
    )),
    CONSTRAINT chk_ai_rmd_nonneg         CHECK (
        completed >= 0 AND succeeded >= 0 AND technical_failed >= 0
        AND cancelled >= 0 AND denied >= 0 AND unknown >= 0
        AND timed_count >= 0 AND total_duration_ms >= 0 AND max_duration_ms >= 0
        AND hist_b0_lt100 >= 0 AND hist_b1_lt350 >= 0 AND hist_b2_lt600 >= 0
        AND hist_b3_lt1000 >= 0 AND hist_b4_lt5000 >= 0 AND hist_b5_lt15000 >= 0
        AND hist_b6_ge15000 >= 0
        AND observed_ms >= 0 AND stalls >= 0 AND eligible >= 0 AND dropped >= 0
    ),
    CONSTRAINT chk_ai_rmd_completed_sum  CHECK (
        completed = succeeded + technical_failed + cancelled + denied + unknown
    ),
    CONSTRAINT chk_ai_rmd_denied_unit    CHECK (
        unit = 'admission' OR denied = 0
    ),
    CONSTRAINT chk_ai_rmd_hist_sum       CHECK (
        hist_b0_lt100 + hist_b1_lt350 + hist_b2_lt600 + hist_b3_lt1000
        + hist_b4_lt5000 + hist_b5_lt15000 + hist_b6_ge15000 = timed_count
    )
);

-- -----------------------------------------------------------------------------
-- 2. Receipt journal for atomic batch_id idempotency (recommended retention >= 7d)
-- -----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS public.ai_runtime_metrics_batches (
    batch_id       uuid PRIMARY KEY,
    schema_version smallint NOT NULL CHECK (schema_version = 1),
    entry_count    integer NOT NULL CHECK (entry_count >= 1),
    payload_sha256 char(64) NOT NULL CHECK (payload_sha256 ~ '^[0-9a-f]{64}$'),
    received_at    timestamptz NOT NULL DEFAULT now()
);

-- Verify existing tables compatibility on re-run
DO $$
DECLARE
    v_missing_rmd text[];
    v_missing_bat text[];
BEGIN
    SELECT array_agg(req.col ORDER BY req.col)
      INTO v_missing_rmd
      FROM unnest(ARRAY[
          'id','bucket_date','build_id','aicore_build_id','dwg_build_id',
          'app_version','aicore_version','dwg_core_version','qt_version',
          'environment','host_kind','runner_type','execution_mode','provider_type',
          'tool_name','unit','completed','succeeded','technical_failed','cancelled',
          'denied','unknown','timed_count','total_duration_ms','max_duration_ms',
          'hist_b0_lt100','hist_b1_lt350','hist_b2_lt600','hist_b3_lt1000',
          'hist_b4_lt5000','hist_b5_lt15000','hist_b6_ge15000',
          'observed_ms','stalls','eligible','dropped','updated_at'
      ]) AS req(col)
     WHERE NOT EXISTS (
         SELECT 1 FROM information_schema.columns c
          WHERE c.table_schema = 'public'
            AND c.table_name = 'ai_runtime_metrics_daily'
            AND c.column_name = req.col
     );

    IF v_missing_rmd IS NOT NULL THEN
        RAISE EXCEPTION 'Incompatible existing public.ai_runtime_metrics_daily; missing columns: %', v_missing_rmd;
    END IF;

    SELECT array_agg(req.col ORDER BY req.col)
      INTO v_missing_bat
      FROM unnest(ARRAY['batch_id','schema_version','entry_count','payload_sha256','received_at']) AS req(col)
     WHERE NOT EXISTS (
         SELECT 1 FROM information_schema.columns c
          WHERE c.table_schema = 'public'
            AND c.table_name = 'ai_runtime_metrics_batches'
            AND c.column_name = req.col
     );

    IF v_missing_bat IS NOT NULL THEN
        RAISE EXCEPTION 'Incompatible existing public.ai_runtime_metrics_batches; missing columns: %', v_missing_bat;
    END IF;
END;
$$;

REVOKE ALL ON TABLE public.ai_runtime_metrics_daily FROM PUBLIC;
REVOKE ALL ON TABLE public.ai_runtime_metrics_batches FROM PUBLIC;

-- Indexes
CREATE INDEX IF NOT EXISTS idx_ai_rmd_bucket_unit
    ON public.ai_runtime_metrics_daily (bucket_date DESC, unit);

CREATE INDEX IF NOT EXISTS idx_ai_rmd_aicore_build_date
    ON public.ai_runtime_metrics_daily (aicore_build_id, bucket_date DESC);

CREATE INDEX IF NOT EXISTS idx_ai_rmb_received_at
    ON public.ai_runtime_metrics_batches (received_at);

-- -----------------------------------------------------------------------------
-- 3. Read view: public.v_ai_runtime_metrics_daily
-- -----------------------------------------------------------------------------
CREATE OR REPLACE VIEW public.v_ai_runtime_metrics_daily AS
SELECT
    id,
    bucket_date,
    build_id,
    aicore_build_id,
    dwg_build_id,
    app_version,
    aicore_version,
    dwg_core_version,
    qt_version,
    environment,
    host_kind,
    runner_type,
    execution_mode,
    provider_type,
    tool_name,
    unit,
    completed,
    succeeded,
    technical_failed,
    cancelled,
    denied,
    unknown,
    timed_count,
    total_duration_ms,
    max_duration_ms,
    ARRAY[
        hist_b0_lt100,
        hist_b1_lt350,
        hist_b2_lt600,
        hist_b3_lt1000,
        hist_b4_lt5000,
        hist_b5_lt15000,
        hist_b6_ge15000
    ] AS histogram_buckets,
    observed_ms,
    stalls,
    eligible,
    dropped,
    updated_at
FROM public.ai_runtime_metrics_daily;

REVOKE ALL ON TABLE public.v_ai_runtime_metrics_daily FROM PUBLIC;

-- -----------------------------------------------------------------------------
-- 4. Atomic batch ingest function v1 (SECURITY DEFINER, fixed safe search_path)
--    Replaying the same batch_id is a strict no-op (returns 'duplicate').
--    Reusing a batch_id with a different payload returns 'rejected' ('payload_conflict').
-- -----------------------------------------------------------------------------
CREATE OR REPLACE FUNCTION public.fn_ai_ingest_runtime_metrics_v1(
    p_schema_version smallint,
    p_batch_id       uuid,
    p_entries        jsonb
)
RETURNS TABLE (
    batch_id        uuid,
    status          text,
    reason          text,
    applied_entries integer,
    server_time_utc timestamptz
)
LANGUAGE plpgsql
SECURITY DEFINER
SET search_path = pg_catalog, public
AS $$
#variable_conflict use_column
DECLARE
    v_now            timestamptz := pg_catalog.now();
    v_entry          jsonb;
    v_entry_count    integer;
    v_payload_sha    char(64);
    v_existing_sha   char(64);
    v_inserted_batch uuid;

    v_bucket_date       date;
    v_build_id          varchar(64);
    v_aicore_build_id   varchar(64);
    v_dwg_build_id      varchar(64);
    v_app_version       varchar(48);
    v_aicore_version    varchar(48);
    v_dwg_core_version  varchar(48);
    v_qt_version        varchar(48);
    v_environment       varchar(12);
    v_host_kind         varchar(16);
    v_runner_type       varchar(32);
    v_execution_mode    varchar(32);
    v_provider_type     varchar(32);
    v_tool_name         varchar(96);
    v_unit              varchar(24);
    v_completed         bigint;
    v_succeeded         bigint;
    v_technical_failed  bigint;
    v_cancelled         bigint;
    v_denied            bigint;
    v_unknown           bigint;
    v_timed_count       bigint;
    v_total_duration_ms bigint;
    v_max_duration_ms   bigint;
    v_hb                jsonb;
    v_h0                bigint;
    v_h1                bigint;
    v_h2                bigint;
    v_h3                bigint;
    v_h4                bigint;
    v_h5                bigint;
    v_h6                bigint;
    v_observed_ms       bigint;
    v_stalls            bigint;
    v_eligible          bigint;
    v_dropped           bigint;
BEGIN
    IF p_schema_version IS DISTINCT FROM 1
       OR p_batch_id IS NULL
       OR p_entries IS NULL
       OR pg_catalog.jsonb_typeof(p_entries) <> 'array'
    THEN
        RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
        RETURN;
    END IF;

    v_entry_count := pg_catalog.jsonb_array_length(p_entries);
    IF v_entry_count < 1 THEN
        RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
        RETURN;
    END IF;

    -- Pass 1: Validate every entry before mutating any state
    FOR v_entry IN SELECT value FROM pg_catalog.jsonb_array_elements(p_entries) LOOP
        IF pg_catalog.jsonb_typeof(v_entry) <> 'object' THEN
            RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
            RETURN;
        END IF;

        IF (v_entry ->> 'bucket_date') IS NULL OR (v_entry ->> 'bucket_date') !~ '^\d{4}-\d{2}-\d{2}$' THEN
            RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
            RETURN;
        END IF;

        BEGIN
            v_bucket_date := (v_entry ->> 'bucket_date')::date;
        EXCEPTION WHEN others THEN
            RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
            RETURN;
        END;

        v_build_id         := v_entry ->> 'build_id';
        v_aicore_build_id  := v_entry ->> 'aicore_build_id';
        v_dwg_build_id     := v_entry ->> 'dwg_build_id';
        v_app_version      := v_entry ->> 'app_version';
        v_aicore_version   := v_entry ->> 'aicore_version';
        v_dwg_core_version := v_entry ->> 'dwg_core_version';
        v_qt_version       := v_entry ->> 'qt_version';
        v_environment      := v_entry ->> 'environment';
        v_host_kind        := v_entry ->> 'host_kind';
        v_runner_type      := v_entry ->> 'runner_type';
        v_execution_mode   := v_entry ->> 'execution_mode';
        v_provider_type    := v_entry ->> 'provider_type';
        v_tool_name        := v_entry ->> 'tool_name';
        v_unit             := v_entry ->> 'unit';

        IF v_build_id IS NULL OR pg_catalog.length(pg_catalog.btrim(v_build_id)) = 0
           OR v_aicore_build_id IS NULL OR pg_catalog.length(pg_catalog.btrim(v_aicore_build_id)) = 0
           OR v_dwg_build_id IS NULL OR pg_catalog.length(pg_catalog.btrim(v_dwg_build_id)) = 0
           OR v_app_version IS NULL OR pg_catalog.length(pg_catalog.btrim(v_app_version)) = 0
           OR v_aicore_version IS NULL OR pg_catalog.length(pg_catalog.btrim(v_aicore_version)) = 0
           OR v_dwg_core_version IS NULL OR pg_catalog.length(pg_catalog.btrim(v_dwg_core_version)) = 0
           OR v_qt_version IS NULL OR pg_catalog.length(pg_catalog.btrim(v_qt_version)) = 0
           OR v_environment NOT IN ('prod', 'pilot', 'test')
           OR v_host_kind NOT IN ('vproject', 'standalone')
           OR v_runner_type NOT IN ('agent_runner','legacy_chat','parallel_read','plan_staging','cli_check','unknown','not_used')
           OR v_execution_mode NOT IN ('interactive','batch','replay','headless','unknown','not_used')
           OR v_provider_type NOT IN ('openai_compat','anthropic','gemini','ollama','cli_subscription','local_replay','unknown','not_used')
           OR v_tool_name IS NULL OR v_tool_name !~ '^[a-z0-9_.-]+$'
           OR v_unit NOT IN ('tool_attempt','turn','model_request','admission','gui_observation','delivery')
        THEN
            RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
            RETURN;
        END IF;

        v_hb := v_entry -> 'histogram_buckets';
        IF v_hb IS NULL OR pg_catalog.jsonb_typeof(v_hb) <> 'array' OR pg_catalog.jsonb_array_length(v_hb) <> 7 THEN
            RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
            RETURN;
        END IF;

        BEGIN
            v_completed         := (v_entry ->> 'completed')::bigint;
            v_succeeded         := (v_entry ->> 'succeeded')::bigint;
            v_technical_failed  := (v_entry ->> 'technical_failed')::bigint;
            v_cancelled         := (v_entry ->> 'cancelled')::bigint;
            v_denied            := (v_entry ->> 'denied')::bigint;
            v_unknown           := (v_entry ->> 'unknown')::bigint;
            v_timed_count       := (v_entry ->> 'timed_count')::bigint;
            v_total_duration_ms := (v_entry ->> 'total_duration_ms')::bigint;
            v_max_duration_ms   := (v_entry ->> 'max_duration_ms')::bigint;
            v_h0                := (v_hb ->> 0)::bigint;
            v_h1                := (v_hb ->> 1)::bigint;
            v_h2                := (v_hb ->> 2)::bigint;
            v_h3                := (v_hb ->> 3)::bigint;
            v_h4                := (v_hb ->> 4)::bigint;
            v_h5                := (v_hb ->> 5)::bigint;
            v_h6                := (v_hb ->> 6)::bigint;
            v_observed_ms       := COALESCE((v_entry ->> 'observed_ms')::bigint, 0);
            v_stalls            := COALESCE((v_entry ->> 'stalls')::bigint, 0);
            v_eligible          := COALESCE((v_entry ->> 'eligible')::bigint, 0);
            v_dropped           := COALESCE((v_entry ->> 'dropped')::bigint, 0);
        EXCEPTION WHEN others THEN
            RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
            RETURN;
        END;

        IF v_completed IS NULL OR v_succeeded IS NULL OR v_technical_failed IS NULL
           OR v_cancelled IS NULL OR v_denied IS NULL OR v_unknown IS NULL
           OR v_timed_count IS NULL OR v_total_duration_ms IS NULL OR v_max_duration_ms IS NULL
           OR v_h0 IS NULL OR v_h1 IS NULL OR v_h2 IS NULL OR v_h3 IS NULL
           OR v_h4 IS NULL OR v_h5 IS NULL OR v_h6 IS NULL
           OR v_completed < 0 OR v_succeeded < 0 OR v_technical_failed < 0
           OR v_cancelled < 0 OR v_denied < 0 OR v_unknown < 0
           OR v_timed_count < 0 OR v_total_duration_ms < 0 OR v_max_duration_ms < 0
           OR v_h0 < 0 OR v_h1 < 0 OR v_h2 < 0 OR v_h3 < 0 OR v_h4 < 0 OR v_h5 < 0 OR v_h6 < 0
           OR v_observed_ms < 0 OR v_stalls < 0 OR v_eligible < 0 OR v_dropped < 0
           OR v_completed <> (v_succeeded + v_technical_failed + v_cancelled + v_denied + v_unknown)
           OR (v_unit <> 'admission' AND v_denied <> 0)
           OR (v_h0 + v_h1 + v_h2 + v_h3 + v_h4 + v_h5 + v_h6) <> v_timed_count
        THEN
            RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'invalid_schema'::text, 0, v_now;
            RETURN;
        END IF;
    END LOOP;

    -- Pass 2: Atomically register batch receipt for idempotency
    v_payload_sha := pg_catalog.encode(
        pg_catalog.sha256(pg_catalog.convert_to(p_entries::text, 'UTF8')),
        'hex'
    )::char(64);

    INSERT INTO public.ai_runtime_metrics_batches (
        batch_id, schema_version, entry_count, payload_sha256, received_at
    ) VALUES (
        p_batch_id, p_schema_version, v_entry_count, v_payload_sha, v_now
    )
    ON CONFLICT (batch_id) DO NOTHING
    RETURNING ai_runtime_metrics_batches.batch_id INTO v_inserted_batch;

    IF v_inserted_batch IS NULL THEN
        SELECT b.payload_sha256
          INTO v_existing_sha
          FROM public.ai_runtime_metrics_batches b
         WHERE b.batch_id = p_batch_id;

        IF v_existing_sha IS NOT DISTINCT FROM v_payload_sha THEN
            RETURN QUERY SELECT p_batch_id, 'duplicate'::text, 'idempotent_duplicate'::text, 0, v_now;
        ELSE
            RETURN QUERY SELECT p_batch_id, 'rejected'::text, 'payload_conflict'::text, 0, v_now;
        END IF;
        RETURN;
    END IF;

    -- Pass 3: Additively upsert validated entries
    FOR v_entry IN SELECT value FROM pg_catalog.jsonb_array_elements(p_entries) LOOP
        v_hb := v_entry -> 'histogram_buckets';
        INSERT INTO public.ai_runtime_metrics_daily (
            bucket_date,
            build_id, aicore_build_id, dwg_build_id,
            app_version, aicore_version, dwg_core_version, qt_version,
            environment, host_kind,
            runner_type, execution_mode, provider_type, tool_name, unit,
            completed, succeeded, technical_failed, cancelled, denied, unknown,
            timed_count, total_duration_ms, max_duration_ms,
            hist_b0_lt100, hist_b1_lt350, hist_b2_lt600, hist_b3_lt1000,
            hist_b4_lt5000, hist_b5_lt15000, hist_b6_ge15000,
            observed_ms, stalls, eligible, dropped, updated_at
        ) VALUES (
            (v_entry ->> 'bucket_date')::date,
            v_entry ->> 'build_id',
            v_entry ->> 'aicore_build_id',
            v_entry ->> 'dwg_build_id',
            v_entry ->> 'app_version',
            v_entry ->> 'aicore_version',
            v_entry ->> 'dwg_core_version',
            v_entry ->> 'qt_version',
            v_entry ->> 'environment',
            v_entry ->> 'host_kind',
            v_entry ->> 'runner_type',
            v_entry ->> 'execution_mode',
            v_entry ->> 'provider_type',
            v_entry ->> 'tool_name',
            v_entry ->> 'unit',
            (v_entry ->> 'completed')::bigint,
            (v_entry ->> 'succeeded')::bigint,
            (v_entry ->> 'technical_failed')::bigint,
            (v_entry ->> 'cancelled')::bigint,
            (v_entry ->> 'denied')::bigint,
            (v_entry ->> 'unknown')::bigint,
            (v_entry ->> 'timed_count')::bigint,
            (v_entry ->> 'total_duration_ms')::bigint,
            (v_entry ->> 'max_duration_ms')::bigint,
            (v_hb ->> 0)::bigint,
            (v_hb ->> 1)::bigint,
            (v_hb ->> 2)::bigint,
            (v_hb ->> 3)::bigint,
            (v_hb ->> 4)::bigint,
            (v_hb ->> 5)::bigint,
            (v_hb ->> 6)::bigint,
            COALESCE((v_entry ->> 'observed_ms')::bigint, 0),
            COALESCE((v_entry ->> 'stalls')::bigint, 0),
            COALESCE((v_entry ->> 'eligible')::bigint, 0),
            COALESCE((v_entry ->> 'dropped')::bigint, 0),
            v_now
        )
        ON CONFLICT ON CONSTRAINT uq_ai_rmd_key DO UPDATE SET
            completed         = public.ai_runtime_metrics_daily.completed         + EXCLUDED.completed,
            succeeded         = public.ai_runtime_metrics_daily.succeeded         + EXCLUDED.succeeded,
            technical_failed  = public.ai_runtime_metrics_daily.technical_failed  + EXCLUDED.technical_failed,
            cancelled         = public.ai_runtime_metrics_daily.cancelled         + EXCLUDED.cancelled,
            denied            = public.ai_runtime_metrics_daily.denied            + EXCLUDED.denied,
            unknown           = public.ai_runtime_metrics_daily.unknown           + EXCLUDED.unknown,
            timed_count       = public.ai_runtime_metrics_daily.timed_count       + EXCLUDED.timed_count,
            total_duration_ms = public.ai_runtime_metrics_daily.total_duration_ms + EXCLUDED.total_duration_ms,
            max_duration_ms   = GREATEST(public.ai_runtime_metrics_daily.max_duration_ms, EXCLUDED.max_duration_ms),
            hist_b0_lt100     = public.ai_runtime_metrics_daily.hist_b0_lt100     + EXCLUDED.hist_b0_lt100,
            hist_b1_lt350     = public.ai_runtime_metrics_daily.hist_b1_lt350     + EXCLUDED.hist_b1_lt350,
            hist_b2_lt600     = public.ai_runtime_metrics_daily.hist_b2_lt600     + EXCLUDED.hist_b2_lt600,
            hist_b3_lt1000    = public.ai_runtime_metrics_daily.hist_b3_lt1000    + EXCLUDED.hist_b3_lt1000,
            hist_b4_lt5000    = public.ai_runtime_metrics_daily.hist_b4_lt5000    + EXCLUDED.hist_b4_lt5000,
            hist_b5_lt15000   = public.ai_runtime_metrics_daily.hist_b5_lt15000   + EXCLUDED.hist_b5_lt15000,
            hist_b6_ge15000   = public.ai_runtime_metrics_daily.hist_b6_ge15000   + EXCLUDED.hist_b6_ge15000,
            observed_ms       = public.ai_runtime_metrics_daily.observed_ms       + EXCLUDED.observed_ms,
            stalls            = public.ai_runtime_metrics_daily.stalls            + EXCLUDED.stalls,
            eligible          = public.ai_runtime_metrics_daily.eligible          + EXCLUDED.eligible,
            dropped           = public.ai_runtime_metrics_daily.dropped           + EXCLUDED.dropped,
            updated_at        = v_now;
    END LOOP;

    RETURN QUERY SELECT p_batch_id, 'accepted'::text, 'ok'::text, v_entry_count, v_now;
END;
$$;

REVOKE ALL ON FUNCTION public.fn_ai_ingest_runtime_metrics_v1(smallint, uuid, jsonb) FROM PUBLIC;

COMMIT;
