-- =============================================================================
-- W7-5-01 · Migration A: Centralized Runtime Anomalies v1 (PostgreSQL 12+)
-- Contract: docs/specs/W7_RUNTIME_TELEMETRY.md §4-§6, qa/contracts/
--
-- Idempotent & safe to re-run: verifies existing table schema on re-apply,
-- never drops tables or data, never touches ai_audit_log / v_ai_audit_log.
-- =============================================================================

BEGIN;

-- -----------------------------------------------------------------------------
-- 1. Canonical fingerprint SHA-256 helper (matches fingerprint_test_vectors.json)
--    Canonical UTF-8 JSON array without spaces:
--    [fingerprint_version,kind,stage,tool_name,provider_type,error_code,runner_type,execution_mode]
-- -----------------------------------------------------------------------------
CREATE OR REPLACE FUNCTION public.fn_ai_compute_runtime_fingerprint_v1(
    p_fingerprint_version smallint,
    p_kind                text,
    p_stage               text,
    p_tool_name           text,
    p_provider_type       text,
    p_error_code          text,
    p_runner_type         text,
    p_execution_mode      text
)
RETURNS char(64)
LANGUAGE sql
IMMUTABLE
STRICT
PARALLEL SAFE
SET search_path = pg_catalog
AS $$
    SELECT pg_catalog.encode(
        pg_catalog.sha256(
            pg_catalog.convert_to(
                '[' || p_fingerprint_version::text
                    || ',' || pg_catalog.to_json(p_kind)::text
                    || ',' || pg_catalog.to_json(p_stage)::text
                    || ',' || pg_catalog.to_json(p_tool_name)::text
                    || ',' || pg_catalog.to_json(p_provider_type)::text
                    || ',' || pg_catalog.to_json(p_error_code)::text
                    || ',' || pg_catalog.to_json(p_runner_type)::text
                    || ',' || pg_catalog.to_json(p_execution_mode)::text
                    || ']',
                'UTF8'
            )
        ),
        'hex'
    )::char(64);
$$;

REVOKE ALL ON FUNCTION public.fn_ai_compute_runtime_fingerprint_v1(
    smallint, text, text, text, text, text, text, text
) FROM PUBLIC;

-- -----------------------------------------------------------------------------
-- 2. Strict per-kind flat details validator (returns 'ok' or rejection reason)
-- -----------------------------------------------------------------------------
CREATE OR REPLACE FUNCTION public.fn_ai_validate_runtime_anomaly_details_v1(
    p_kind    text,
    p_details jsonb
)
RETURNS text
LANGUAGE plpgsql
IMMUTABLE
PARALLEL SAFE
SET search_path = pg_catalog
AS $$
DECLARE
    v_key   text;
    v_val   jsonb;
    v_type  text;
    v_num   numeric;
    v_str   text;
BEGIN
    IF p_details IS NULL OR pg_catalog.jsonb_typeof(p_details) <> 'object' THEN
        RETURN 'invalid_schema';
    END IF;

    IF pg_catalog.octet_length(p_details::text) > 2048 THEN
        RETURN 'details_too_large';
    END IF;

    FOR v_key, v_val IN SELECT key, value FROM pg_catalog.jsonb_each(p_details) LOOP
        v_type := pg_catalog.jsonb_typeof(v_val);

        -- Flat scalars only (reject nested objects/arrays and nulls)
        IF v_type IN ('object', 'array', 'null') THEN
            RETURN 'invalid_details_key';
        END IF;

        -- Common allowed boolean flags
        IF v_key IN ('clock_skew', 'details_mixed') THEN
            IF v_type <> 'boolean' THEN
                RETURN 'invalid_details_key';
            END IF;
            CONTINUE;
        END IF;

        IF p_kind = 'gui_stall' THEN
            IF v_key = 'operation_class' THEN
                IF v_type <> 'string' THEN RETURN 'invalid_details_key'; END IF;
                v_str := v_val #>> '{}';
                IF v_str NOT IN ('dwg_build','dwg_render','office_render','ui_layout','db_wait','unknown') THEN
                    RETURN 'invalid_details_key';
                END IF;
            ELSIF v_key = 'recovered' THEN
                IF v_type <> 'boolean' THEN RETURN 'invalid_details_key'; END IF;
            ELSE
                RETURN 'invalid_details_key';
            END IF;

        ELSIF p_kind = 'gui_thread_heavy_tool' THEN
            IF v_key = 'heavy' THEN
                IF v_type <> 'boolean' THEN RETURN 'invalid_details_key'; END IF;
            ELSIF v_key = 'on_gui_thread' THEN
                IF v_type <> 'boolean' OR (v_val::text <> 'true') THEN
                    RETURN 'invalid_details_key';
                END IF;
            ELSE
                RETURN 'invalid_details_key';
            END IF;

        ELSIF p_kind = 'tool_error' THEN
            IF v_key = 'retryable' THEN
                IF v_type <> 'boolean' THEN RETURN 'invalid_details_key'; END IF;
            ELSIF v_key = 'attempt_bucket' THEN
                IF v_type <> 'string' THEN RETURN 'invalid_details_key'; END IF;
                v_str := v_val #>> '{}';
                IF v_str NOT IN ('1', '2', '3+') THEN
                    RETURN 'invalid_details_key';
                END IF;
            ELSE
                RETURN 'invalid_details_key';
            END IF;

        ELSIF p_kind = 'chat_error' THEN
            IF v_key = 'http_class' THEN
                IF v_type <> 'string' THEN RETURN 'invalid_details_key'; END IF;
                v_str := v_val #>> '{}';
                IF v_str NOT IN ('none', '4xx', '5xx') THEN
                    RETURN 'invalid_details_key';
                END IF;
            ELSIF v_key = 'streaming' THEN
                IF v_type <> 'boolean' THEN RETURN 'invalid_details_key'; END IF;
            ELSE
                RETURN 'invalid_details_key';
            END IF;

        ELSIF p_kind = 'tool_slow' THEN
            IF v_key = 'heavy' THEN
                IF v_type <> 'boolean' THEN RETURN 'invalid_details_key'; END IF;
            ELSE
                RETURN 'invalid_details_key';
            END IF;

        ELSIF p_kind = 'deliverable_anomaly' THEN
            IF v_key = 'reason' THEN
                IF v_type <> 'string' THEN RETURN 'invalid_details_key'; END IF;
                v_str := v_val #>> '{}';
                IF v_str NOT IN ('duplicate', 'missing', 'stale', 'unverified') THEN
                    RETURN 'invalid_details_key';
                END IF;
            ELSIF v_key = 'format' THEN
                IF v_type <> 'string' THEN RETURN 'invalid_details_key'; END IF;
                v_str := v_val #>> '{}';
                IF v_str NOT IN ('dwg','dxf','pdf','xlsx','docx','ifc','step','png','other') THEN
                    RETURN 'invalid_details_key';
                END IF;
            ELSIF v_key IN ('expected_count', 'actual_count') THEN
                IF v_type <> 'number' THEN RETURN 'invalid_details_key'; END IF;
                v_num := (v_val #>> '{}')::numeric;
                IF v_num <> pg_catalog.trunc(v_num) OR v_num < 0 OR v_num > 65535 THEN
                    RETURN 'invalid_details_key';
                END IF;
            ELSE
                RETURN 'invalid_details_key';
            END IF;

        ELSE
            RETURN 'invalid_schema';
        END IF;
    END LOOP;

    RETURN 'ok';
END;
$$;

REVOKE ALL ON FUNCTION public.fn_ai_validate_runtime_anomaly_details_v1(text, jsonb) FROM PUBLIC;

-- -----------------------------------------------------------------------------
-- 3. Base table: public.ai_runtime_anomalies
-- -----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS public.ai_runtime_anomalies (
    id                  bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    event_id            uuid NOT NULL UNIQUE,
    schema_version      smallint NOT NULL,
    fingerprint_version smallint NOT NULL,
    created_at          timestamptz NOT NULL DEFAULT now(),
    occurred_at         timestamptz NOT NULL,
    last_occurred_at    timestamptz NOT NULL,
    build_id            varchar(64) NOT NULL,
    aicore_build_id     varchar(64) NOT NULL,
    dwg_build_id        varchar(64) NOT NULL,
    app_version         varchar(48) NOT NULL,
    aicore_version      varchar(48) NOT NULL,
    dwg_core_version    varchar(48) NOT NULL,
    qt_version          varchar(48) NOT NULL,
    environment         varchar(12) NOT NULL,
    host_kind           varchar(16) NOT NULL,
    installation_id     uuid NULL,
    process_id          uuid NOT NULL,
    session_id          uuid NULL,
    run_id              uuid NULL,
    kind                varchar(48) NOT NULL,
    severity            smallint NOT NULL,
    stage               varchar(32) NOT NULL,
    runner_type         varchar(32) NOT NULL,
    execution_mode      varchar(32) NOT NULL,
    provider_type       varchar(32) NOT NULL,
    tool_name           varchar(96) NOT NULL,
    error_code          varchar(64) NOT NULL,
    fingerprint         char(64) NOT NULL,
    occurrence_count    integer NOT NULL,
    duration_ms         bigint NULL,
    max_duration_ms     bigint NULL,
    total_duration_ms   bigint NULL,
    details             jsonb NOT NULL DEFAULT '{}'::jsonb,

    CONSTRAINT chk_ai_ra_schema_version      CHECK (schema_version = 1),
    CONSTRAINT chk_ai_ra_fp_version          CHECK (fingerprint_version = 1),
    CONSTRAINT chk_ai_ra_time_order          CHECK (last_occurred_at >= occurred_at),
    CONSTRAINT chk_ai_ra_build_nonempty      CHECK (
        length(btrim(build_id)) > 0
        AND length(btrim(aicore_build_id)) > 0
        AND length(btrim(dwg_build_id)) > 0
        AND length(btrim(app_version)) > 0
        AND length(btrim(aicore_version)) > 0
        AND length(btrim(dwg_core_version)) > 0
        AND length(btrim(qt_version)) > 0
    ),
    CONSTRAINT chk_ai_ra_environment         CHECK (environment IN ('prod', 'pilot', 'test')),
    CONSTRAINT chk_ai_ra_host_kind           CHECK (host_kind IN ('vproject', 'standalone')),
    CONSTRAINT chk_ai_ra_kind                CHECK (kind IN (
        'gui_stall', 'gui_thread_heavy_tool', 'tool_error',
        'chat_error', 'tool_slow', 'deliverable_anomaly'
    )),
    CONSTRAINT chk_ai_ra_severity            CHECK (severity BETWEEN 1 AND 4),
    CONSTRAINT chk_ai_ra_stage               CHECK (stage IN (
        'startup', 'host_init', 'db_init', 'policy', 'chat_idle',
        'turn_dispatch', 'model_request', 'tool_execution',
        'deliverable_verify', 'ui_present', 'ui_preview', 'ui_input',
        'shutdown', 'unknown', 'not_used'
    )),
    CONSTRAINT chk_ai_ra_runner_type         CHECK (runner_type IN (
        'agent_runner', 'legacy_chat', 'parallel_read', 'plan_staging',
        'cli_check', 'unknown', 'not_used'
    )),
    CONSTRAINT chk_ai_ra_execution_mode      CHECK (execution_mode IN (
        'interactive', 'batch', 'replay', 'headless', 'unknown', 'not_used'
    )),
    CONSTRAINT chk_ai_ra_provider_type       CHECK (provider_type IN (
        'openai_compat', 'anthropic', 'gemini', 'ollama',
        'cli_subscription', 'local_replay', 'unknown', 'not_used'
    )),
    CONSTRAINT chk_ai_ra_tool_name           CHECK (tool_name ~ '^[a-z0-9_.-]+$'),
    CONSTRAINT chk_ai_ra_error_code          CHECK (error_code ~ '^[a-z0-9_.-]+$'),
    CONSTRAINT chk_ai_ra_fingerprint_hex     CHECK (fingerprint ~ '^[0-9a-f]{64}$'),
    CONSTRAINT chk_ai_ra_occurrence_pos      CHECK (occurrence_count >= 1),
    CONSTRAINT chk_ai_ra_duration_bounds     CHECK (
        (duration_ms IS NULL AND max_duration_ms IS NULL AND total_duration_ms IS NULL)
        OR (
            duration_ms IS NOT NULL
            AND max_duration_ms IS NOT NULL
            AND total_duration_ms IS NOT NULL
            AND duration_ms >= 0
            AND duration_ms <= max_duration_ms
            AND max_duration_ms <= total_duration_ms
            AND (occurrence_count > 1 OR (duration_ms = max_duration_ms AND max_duration_ms = total_duration_ms))
        )
    ),
    CONSTRAINT chk_ai_ra_details_object      CHECK (jsonb_typeof(details) = 'object'),
    CONSTRAINT chk_ai_ra_details_size        CHECK (octet_length(details::text) <= 2048),
    CONSTRAINT chk_ai_ra_details_allowlist   CHECK (
        public.fn_ai_validate_runtime_anomaly_details_v1(kind, details) = 'ok'
    )
);

-- Verify existing table compatibility on re-run (fail fast if incompatible schema)
DO $$
DECLARE
    v_missing text[];
BEGIN
    SELECT array_agg(req.col ORDER BY req.col)
      INTO v_missing
      FROM unnest(ARRAY[
          'id','event_id','schema_version','fingerprint_version','created_at',
          'occurred_at','last_occurred_at','build_id','aicore_build_id','dwg_build_id',
          'app_version','aicore_version','dwg_core_version','qt_version',
          'environment','host_kind','installation_id','process_id','session_id','run_id',
          'kind','severity','stage','runner_type','execution_mode','provider_type',
          'tool_name','error_code','fingerprint','occurrence_count',
          'duration_ms','max_duration_ms','total_duration_ms','details'
      ]) AS req(col)
     WHERE NOT EXISTS (
         SELECT 1
           FROM information_schema.columns c
          WHERE c.table_schema = 'public'
            AND c.table_name = 'ai_runtime_anomalies'
            AND c.column_name = req.col
     );

    IF v_missing IS NOT NULL THEN
        RAISE EXCEPTION 'Incompatible existing public.ai_runtime_anomalies; missing columns: %', v_missing;
    END IF;
END;
$$;

-- Deny all direct access to PUBLIC on base table
REVOKE ALL ON TABLE public.ai_runtime_anomalies FROM PUBLIC;

-- -----------------------------------------------------------------------------
-- 4. Indexes (keyset pagination & diagnostic filters; no full-JSON GIN index)
-- -----------------------------------------------------------------------------
CREATE INDEX IF NOT EXISTS idx_ai_runtime_anomalies_created_id
    ON public.ai_runtime_anomalies (created_at DESC, id DESC);

CREATE INDEX IF NOT EXISTS idx_ai_runtime_anomalies_kind_created
    ON public.ai_runtime_anomalies (kind, created_at DESC);

CREATE INDEX IF NOT EXISTS idx_ai_runtime_anomalies_fp_created
    ON public.ai_runtime_anomalies (fingerprint, created_at DESC);

CREATE INDEX IF NOT EXISTS idx_ai_runtime_anomalies_aicore_build_created
    ON public.ai_runtime_anomalies (aicore_build_id, created_at DESC);

-- -----------------------------------------------------------------------------
-- 5. Read & Redacted Export Views
-- -----------------------------------------------------------------------------
CREATE OR REPLACE VIEW public.v_ai_runtime_anomalies AS
SELECT
    id,
    event_id,
    schema_version,
    fingerprint_version,
    created_at,
    occurred_at,
    last_occurred_at,
    build_id,
    aicore_build_id,
    dwg_build_id,
    app_version,
    aicore_version,
    dwg_core_version,
    qt_version,
    environment,
    host_kind,
    installation_id,
    process_id,
    session_id,
    run_id,
    kind,
    severity,
    stage,
    runner_type,
    execution_mode,
    provider_type,
    tool_name,
    error_code,
    fingerprint,
    occurrence_count,
    duration_ms,
    max_duration_ms,
    total_duration_ms,
    details
FROM public.ai_runtime_anomalies;

REVOKE ALL ON TABLE public.v_ai_runtime_anomalies FROM PUBLIC;

-- Redacted export view: strictly WITHOUT installation_id, process_id, session_id,
-- run_id, or free-form details.
CREATE OR REPLACE VIEW public.v_ai_runtime_anomalies_export AS
SELECT
    id,
    event_id,
    schema_version,
    fingerprint_version,
    created_at,
    occurred_at,
    last_occurred_at,
    build_id,
    aicore_build_id,
    dwg_build_id,
    app_version,
    aicore_version,
    dwg_core_version,
    qt_version,
    environment,
    host_kind,
    kind,
    severity,
    stage,
    runner_type,
    execution_mode,
    provider_type,
    tool_name,
    error_code,
    fingerprint,
    occurrence_count,
    duration_ms,
    max_duration_ms,
    total_duration_ms
FROM public.ai_runtime_anomalies;

REVOKE ALL ON TABLE public.v_ai_runtime_anomalies_export FROM PUBLIC;

-- -----------------------------------------------------------------------------
-- 6. Parameterized Ingest Function v1 (SECURITY DEFINER, fixed safe search_path)
--    Server assigns created_at = now().
--    Returns: status IN ('accepted','duplicate','rejected'), reason IN ACK_REASONS.
-- -----------------------------------------------------------------------------
CREATE OR REPLACE FUNCTION public.fn_ai_ingest_runtime_anomaly_v1(
    p_event_id            uuid,
    p_schema_version      smallint,
    p_fingerprint_version smallint,
    p_occurred_at         timestamptz,
    p_last_occurred_at    timestamptz,
    p_build_id            varchar(64),
    p_aicore_build_id     varchar(64),
    p_dwg_build_id        varchar(64),
    p_app_version         varchar(48),
    p_aicore_version      varchar(48),
    p_dwg_core_version    varchar(48),
    p_qt_version          varchar(48),
    p_environment         varchar(12),
    p_host_kind           varchar(16),
    p_installation_id     uuid,
    p_process_id          uuid,
    p_session_id          uuid,
    p_run_id              uuid,
    p_kind                varchar(48),
    p_severity            smallint,
    p_stage               varchar(32),
    p_runner_type         varchar(32),
    p_execution_mode      varchar(32),
    p_provider_type       varchar(32),
    p_tool_name           varchar(96),
    p_error_code          varchar(64),
    p_fingerprint         char(64),
    p_occurrence_count    integer,
    p_duration_ms         bigint,
    p_max_duration_ms     bigint,
    p_total_duration_ms   bigint,
    p_details             jsonb DEFAULT '{}'::jsonb
)
RETURNS TABLE (
    event_id        uuid,
    status          text,
    reason          text,
    server_time_utc timestamptz
)
LANGUAGE plpgsql
SECURITY DEFINER
SET search_path = pg_catalog, public
AS $$
#variable_conflict use_column
DECLARE
    v_now            timestamptz := pg_catalog.now();
    v_details        jsonb := COALESCE(p_details, '{}'::jsonb);
    v_details_status text;
    v_expected_fp    char(64);
    v_inserted_id    bigint;
    v_existing       public.ai_runtime_anomalies%ROWTYPE;
BEGIN
    -- 1. Required fields, versions, timestamps, enums, safe codes
    IF p_event_id IS NULL
       OR p_process_id IS NULL
       OR p_schema_version IS DISTINCT FROM 1
       OR p_fingerprint_version IS DISTINCT FROM 1
       OR p_occurred_at IS NULL
       OR p_last_occurred_at IS NULL
       OR p_last_occurred_at < p_occurred_at
       OR p_build_id IS NULL OR pg_catalog.length(pg_catalog.btrim(p_build_id)) = 0
       OR p_aicore_build_id IS NULL OR pg_catalog.length(pg_catalog.btrim(p_aicore_build_id)) = 0
       OR p_dwg_build_id IS NULL OR pg_catalog.length(pg_catalog.btrim(p_dwg_build_id)) = 0
       OR p_app_version IS NULL OR pg_catalog.length(pg_catalog.btrim(p_app_version)) = 0
       OR p_aicore_version IS NULL OR pg_catalog.length(pg_catalog.btrim(p_aicore_version)) = 0
       OR p_dwg_core_version IS NULL OR pg_catalog.length(pg_catalog.btrim(p_dwg_core_version)) = 0
       OR p_qt_version IS NULL OR pg_catalog.length(pg_catalog.btrim(p_qt_version)) = 0
       OR p_environment NOT IN ('prod', 'pilot', 'test')
       OR p_host_kind NOT IN ('vproject', 'standalone')
       OR p_kind NOT IN ('gui_stall','gui_thread_heavy_tool','tool_error','chat_error','tool_slow','deliverable_anomaly')
       OR p_severity IS NULL OR p_severity < 1 OR p_severity > 4
       OR p_stage NOT IN (
           'startup','host_init','db_init','policy','chat_idle','turn_dispatch',
           'model_request','tool_execution','deliverable_verify','ui_present',
           'ui_preview','ui_input','shutdown','unknown','not_used'
       )
       OR p_runner_type NOT IN (
           'agent_runner','legacy_chat','parallel_read','plan_staging','cli_check','unknown','not_used'
       )
       OR p_execution_mode NOT IN (
           'interactive','batch','replay','headless','unknown','not_used'
       )
       OR p_provider_type NOT IN (
           'openai_compat','anthropic','gemini','ollama','cli_subscription','local_replay','unknown','not_used'
       )
       OR p_tool_name IS NULL OR p_tool_name !~ '^[a-z0-9_.-]+$'
       OR p_error_code IS NULL OR p_error_code !~ '^[a-z0-9_.-]+$'
       OR p_fingerprint IS NULL OR p_fingerprint !~ '^[0-9a-f]{64}$'
       OR p_occurrence_count IS NULL OR p_occurrence_count < 1
    THEN
        RETURN QUERY SELECT p_event_id, 'rejected'::text, 'invalid_schema'::text, v_now;
        RETURN;
    END IF;

    -- 2. Verify canonical SHA-256 fingerprint
    v_expected_fp := public.fn_ai_compute_runtime_fingerprint_v1(
        p_fingerprint_version,
        p_kind,
        p_stage,
        p_tool_name,
        p_provider_type,
        p_error_code,
        p_runner_type,
        p_execution_mode
    );
    IF p_fingerprint IS DISTINCT FROM v_expected_fp THEN
        RETURN QUERY SELECT p_event_id, 'rejected'::text, 'invalid_schema'::text, v_now;
        RETURN;
    END IF;

    -- 3. Duration bounds check
    IF NOT (
        (p_duration_ms IS NULL AND p_max_duration_ms IS NULL AND p_total_duration_ms IS NULL)
        OR (
            p_duration_ms IS NOT NULL
            AND p_max_duration_ms IS NOT NULL
            AND p_total_duration_ms IS NOT NULL
            AND p_duration_ms >= 0
            AND p_duration_ms <= p_max_duration_ms
            AND p_max_duration_ms <= p_total_duration_ms
            AND (p_occurrence_count > 1 OR (p_duration_ms = p_max_duration_ms AND p_max_duration_ms = p_total_duration_ms))
        )
    ) THEN
        RETURN QUERY SELECT p_event_id, 'rejected'::text, 'invalid_duration_bounds'::text, v_now;
        RETURN;
    END IF;

    -- 4. Details size & per-kind allowlist check
    v_details_status := public.fn_ai_validate_runtime_anomaly_details_v1(p_kind, v_details);
    IF v_details_status <> 'ok' THEN
        RETURN QUERY SELECT p_event_id, 'rejected'::text, v_details_status, v_now;
        RETURN;
    END IF;

    -- 5. Idempotent insert (server assigns created_at = v_now)
    INSERT INTO public.ai_runtime_anomalies (
        event_id, schema_version, fingerprint_version, created_at,
        occurred_at, last_occurred_at,
        build_id, aicore_build_id, dwg_build_id,
        app_version, aicore_version, dwg_core_version, qt_version,
        environment, host_kind,
        installation_id, process_id, session_id, run_id,
        kind, severity, stage, runner_type, execution_mode, provider_type,
        tool_name, error_code, fingerprint,
        occurrence_count, duration_ms, max_duration_ms, total_duration_ms, details
    ) VALUES (
        p_event_id, p_schema_version, p_fingerprint_version, v_now,
        p_occurred_at, p_last_occurred_at,
        p_build_id, p_aicore_build_id, p_dwg_build_id,
        p_app_version, p_aicore_version, p_dwg_core_version, p_qt_version,
        p_environment, p_host_kind,
        p_installation_id, p_process_id, p_session_id, p_run_id,
        p_kind, p_severity, p_stage, p_runner_type, p_execution_mode, p_provider_type,
        p_tool_name, p_error_code, p_fingerprint,
        p_occurrence_count, p_duration_ms, p_max_duration_ms, p_total_duration_ms, v_details
    )
    ON CONFLICT (event_id) DO NOTHING
    RETURNING id INTO v_inserted_id;

    IF v_inserted_id IS NOT NULL THEN
        RETURN QUERY SELECT p_event_id, 'accepted'::text, 'ok'::text, v_now;
        RETURN;
    END IF;

    -- 6. Conflict on event_id: distinguish identical retry vs payload conflict
    SELECT *
      INTO v_existing
      FROM public.ai_runtime_anomalies a
     WHERE a.event_id = p_event_id;

    IF v_existing.schema_version      IS NOT DISTINCT FROM p_schema_version
       AND v_existing.fingerprint_version IS NOT DISTINCT FROM p_fingerprint_version
       AND v_existing.occurred_at     IS NOT DISTINCT FROM p_occurred_at
       AND v_existing.last_occurred_at IS NOT DISTINCT FROM p_last_occurred_at
       AND v_existing.build_id        IS NOT DISTINCT FROM p_build_id
       AND v_existing.aicore_build_id IS NOT DISTINCT FROM p_aicore_build_id
       AND v_existing.dwg_build_id    IS NOT DISTINCT FROM p_dwg_build_id
       AND v_existing.app_version     IS NOT DISTINCT FROM p_app_version
       AND v_existing.aicore_version  IS NOT DISTINCT FROM p_aicore_version
       AND v_existing.dwg_core_version IS NOT DISTINCT FROM p_dwg_core_version
       AND v_existing.qt_version      IS NOT DISTINCT FROM p_qt_version
       AND v_existing.environment     IS NOT DISTINCT FROM p_environment
       AND v_existing.host_kind       IS NOT DISTINCT FROM p_host_kind
       AND v_existing.installation_id IS NOT DISTINCT FROM p_installation_id
       AND v_existing.process_id      IS NOT DISTINCT FROM p_process_id
       AND v_existing.session_id      IS NOT DISTINCT FROM p_session_id
       AND v_existing.run_id          IS NOT DISTINCT FROM p_run_id
       AND v_existing.kind            IS NOT DISTINCT FROM p_kind
       AND v_existing.severity        IS NOT DISTINCT FROM p_severity
       AND v_existing.stage           IS NOT DISTINCT FROM p_stage
       AND v_existing.runner_type     IS NOT DISTINCT FROM p_runner_type
       AND v_existing.execution_mode  IS NOT DISTINCT FROM p_execution_mode
       AND v_existing.provider_type   IS NOT DISTINCT FROM p_provider_type
       AND v_existing.tool_name       IS NOT DISTINCT FROM p_tool_name
       AND v_existing.error_code      IS NOT DISTINCT FROM p_error_code
       AND v_existing.fingerprint     IS NOT DISTINCT FROM p_fingerprint
       AND v_existing.occurrence_count IS NOT DISTINCT FROM p_occurrence_count
       AND v_existing.duration_ms     IS NOT DISTINCT FROM p_duration_ms
       AND v_existing.max_duration_ms IS NOT DISTINCT FROM p_max_duration_ms
       AND v_existing.total_duration_ms IS NOT DISTINCT FROM p_total_duration_ms
       AND v_existing.details         IS NOT DISTINCT FROM v_details
    THEN
        RETURN QUERY SELECT p_event_id, 'duplicate'::text, 'idempotent_duplicate'::text, v_now;
    ELSE
        RETURN QUERY SELECT p_event_id, 'rejected'::text, 'payload_conflict'::text, v_now;
    END IF;
END;
$$;

REVOKE ALL ON FUNCTION public.fn_ai_ingest_runtime_anomaly_v1(
    uuid, smallint, smallint, timestamptz, timestamptz,
    varchar, varchar, varchar, varchar, varchar, varchar, varchar,
    varchar, varchar, uuid, uuid, uuid, uuid,
    varchar, smallint, varchar, varchar, varchar, varchar,
    varchar, varchar, char, integer, bigint, bigint, bigint, jsonb
) FROM PUBLIC;

COMMIT;
