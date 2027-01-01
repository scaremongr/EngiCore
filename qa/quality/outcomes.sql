-- W8 R1-03, PG12+. Apply as a dedicated owner. Provision application grants separately.
BEGIN;

CREATE TABLE IF NOT EXISTS public.ai_quality_config (
    id smallint PRIMARY KEY DEFAULT 1 CHECK (id = 1),
    org_id varchar(64) NOT NULL DEFAULT 'default_test_org',
    environment varchar(12) NOT NULL DEFAULT 'test' CHECK (environment IN ('test','pilot','prod')),
    feedback_enabled boolean NOT NULL DEFAULT true,
    allow_details boolean NOT NULL DEFAULT true,
    retention_days integer NOT NULL DEFAULT 90 CHECK (retention_days BETWEEN 7 AND 365),
    rate_limit_per_min integer NOT NULL DEFAULT 30 CHECK (rate_limit_per_min BETWEEN 1 AND 600),
    updated_at timestamptz NOT NULL DEFAULT now()
);
ALTER TABLE public.ai_quality_config
    ADD COLUMN IF NOT EXISTS allow_details boolean NOT NULL DEFAULT true;
INSERT INTO public.ai_quality_config (id) VALUES (1) ON CONFLICT (id) DO NOTHING;
REVOKE ALL ON public.ai_quality_config FROM PUBLIC;

CREATE TABLE IF NOT EXISTS public.ai_user_feedback (
    answer_id uuid PRIMARY KEY,
    revision integer NOT NULL CHECK (revision > 0),
    day date NOT NULL,
    build_id varchar(64) NOT NULL CHECK (build_id ~ '^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$'),
    delivery text NOT NULL CHECK (delivery IN ('answer','verified_delivery','draft','partial_result','error')),
    rating text NOT NULL,
    reason text NOT NULL,
    received_at timestamptz NOT NULL DEFAULT now(),
    org_id varchar(64) NOT NULL DEFAULT 'default_test_org',
    environment varchar(12) NOT NULL DEFAULT 'test',
    actor_hash char(64),
    CHECK ((rating IN ('unrated','positive') AND reason='none') OR
           (rating='negative' AND reason IN
            ('incorrect','incomplete','missing_files','slow','freeze','misunderstood','other')))
);
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS org_id varchar(64) NOT NULL DEFAULT 'default_test_org';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS environment varchar(12) NOT NULL DEFAULT 'test';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS actor_hash char(64);
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS aicore_build_id varchar(64) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS dwg_build_id varchar(64) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS app_version varchar(48) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS aicore_version varchar(48) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS dwg_core_version varchar(48) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS runner_type varchar(32) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS operation_class varchar(32) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS provider_type varchar(32) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS verification_status varchar(24) NOT NULL DEFAULT 'not_applicable';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS model_tag varchar(64) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS execution_mode varchar(32) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS reasoning_effort varchar(24) NOT NULL DEFAULT 'unknown';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS outcome_signal varchar(32) NOT NULL DEFAULT 'none';
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS turn_ms integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS ttft_ms integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS tool_calls integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS tool_errors integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback
    ADD COLUMN IF NOT EXISTS max_gui_stall_ms integer NOT NULL DEFAULT 0;

DO $$
BEGIN
    IF NOT EXISTS (
        SELECT 1 FROM pg_catalog.pg_constraint
         WHERE conrelid = 'public.ai_user_feedback'::pg_catalog.regclass
           AND conname = 'chk_ai_uf_verification_status'
    ) THEN
        ALTER TABLE public.ai_user_feedback
            ADD CONSTRAINT chk_ai_uf_verification_status
            CHECK (verification_status IN ('verified','unverified','failed','not_applicable','unknown'));
    END IF;
    IF NOT EXISTS (
        SELECT 1 FROM pg_catalog.pg_constraint
         WHERE conrelid = 'public.ai_user_feedback'::pg_catalog.regclass
           AND conname = 'chk_ai_uf_outcome_signal'
    ) THEN
        ALTER TABLE public.ai_user_feedback
            ADD CONSTRAINT chk_ai_uf_outcome_signal
            CHECK (outcome_signal IN ('none','plan_staged','plan_approved','plan_discarded','plan_abandoned','artifact_opened','turn_undone'));
    END IF;
    IF NOT EXISTS (
        SELECT 1 FROM pg_catalog.pg_constraint
         WHERE conrelid = 'public.ai_user_feedback'::pg_catalog.regclass
           AND conname = 'chk_ai_uf_turn_metrics'
    ) THEN
        ALTER TABLE public.ai_user_feedback
            ADD CONSTRAINT chk_ai_uf_turn_metrics
            CHECK (turn_ms >= 0 AND ttft_ms >= 0 AND tool_calls >= 0 AND tool_errors >= 0 AND max_gui_stall_ms >= 0);
    END IF;
    IF NOT EXISTS (
        SELECT 1 FROM pg_catalog.pg_constraint
         WHERE conrelid = 'public.ai_user_feedback'::pg_catalog.regclass
           AND conname = 'chk_ai_uf_environment'
    ) THEN
        ALTER TABLE public.ai_user_feedback
            ADD CONSTRAINT chk_ai_uf_environment CHECK (environment IN ('test','pilot','prod'));
    END IF;
    IF NOT EXISTS (
        SELECT 1 FROM pg_catalog.pg_constraint
         WHERE conrelid = 'public.ai_user_feedback'::pg_catalog.regclass
           AND conname = 'chk_ai_uf_revision_range'
    ) THEN
        ALTER TABLE public.ai_user_feedback
            ADD CONSTRAINT chk_ai_uf_revision_range CHECK (revision BETWEEN 1 AND 32);
    END IF;
END;
$$;

CREATE INDEX IF NOT EXISTS ix_ai_feedback_day ON public.ai_user_feedback(day,build_id);
REVOKE ALL ON public.ai_user_feedback FROM PUBLIC;

CREATE TABLE IF NOT EXISTS public.ai_quality_rate_limits (
    actor_hash char(64) PRIMARY KEY,
    window_start timestamptz NOT NULL,
    write_count integer NOT NULL DEFAULT 0
);
REVOKE ALL ON public.ai_quality_rate_limits FROM PUBLIC;

-- Tier-2 optional incident context (only written when allow_details = true and client sends incident_details).
-- Cascades automatically when expired Tier-1 rows are purged by fn_ai_quality_purge_expired_v1().
CREATE TABLE IF NOT EXISTS public.ai_user_feedback_details (
    answer_id        uuid PRIMARY KEY REFERENCES public.ai_user_feedback(answer_id) ON DELETE CASCADE,
    revision         integer NOT NULL,
    updated_at       timestamptz NOT NULL DEFAULT now(),
    user_login       varchar(128) NOT NULL DEFAULT '',
    model_id         varchar(160) NOT NULL DEFAULT '',
    execution_mode   varchar(32)  NOT NULL DEFAULT '',
    reasoning_effort varchar(24)  NOT NULL DEFAULT '',
    project_id       integer      NOT NULL DEFAULT 0,
    plot_id          integer      NOT NULL DEFAULT 0,
    file_name        varchar(260) NOT NULL DEFAULT '',
    session_id       varchar(96)  NOT NULL DEFAULT '',
    dlp_redacted     boolean      NOT NULL DEFAULT false,
    user_comment     text         NOT NULL DEFAULT '',
    prompt_excerpt   text         NOT NULL DEFAULT '',
    answer_excerpt   text         NOT NULL DEFAULT '',
    tool_trace       jsonb        NOT NULL DEFAULT '[]'::jsonb,
    w7_run_id        varchar(64)  NOT NULL DEFAULT '',
    turn_ms          integer      NOT NULL DEFAULT 0,
    ttft_ms          integer      NOT NULL DEFAULT 0,
    prompt_tokens    integer      NOT NULL DEFAULT 0,
    completion_tokens integer     NOT NULL DEFAULT 0,
    compaction_count integer      NOT NULL DEFAULT 0,
    max_gui_stall_ms integer      NOT NULL DEFAULT 0,
    CHECK (pg_catalog.char_length(user_comment) <= 2000),
    CHECK (pg_catalog.char_length(prompt_excerpt) <= 4000),
    CHECK (pg_catalog.char_length(answer_excerpt) <= 4000),
    CHECK (pg_catalog.jsonb_typeof(tool_trace) = 'array' AND pg_catalog.octet_length(tool_trace::text) <= 16384)
);
ALTER TABLE public.ai_user_feedback_details
    ADD COLUMN IF NOT EXISTS w7_run_id varchar(64) NOT NULL DEFAULT '';
ALTER TABLE public.ai_user_feedback_details
    ADD COLUMN IF NOT EXISTS turn_ms integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback_details
    ADD COLUMN IF NOT EXISTS ttft_ms integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback_details
    ADD COLUMN IF NOT EXISTS prompt_tokens integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback_details
    ADD COLUMN IF NOT EXISTS completion_tokens integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback_details
    ADD COLUMN IF NOT EXISTS compaction_count integer NOT NULL DEFAULT 0;
ALTER TABLE public.ai_user_feedback_details
    ADD COLUMN IF NOT EXISTS max_gui_stall_ms integer NOT NULL DEFAULT 0;
REVOKE ALL ON public.ai_user_feedback_details FROM PUBLIC;

-- Feedback can change after the original day. Always use the last revision.
-- Strictly zero PII: expose only aggregate dimensions and counts.
CREATE OR REPLACE VIEW public.v_ai_task_metrics_daily AS
SELECT day, build_id, delivery, rating, reason, count(*) AS answers
FROM public.ai_user_feedback
GROUP BY day, build_id, delivery, rating, reason;
REVOKE ALL ON public.v_ai_task_metrics_daily FROM PUBLIC;

CREATE OR REPLACE VIEW public.v_ai_quality_dimensions_daily AS
SELECT day, build_id, aicore_build_id, dwg_build_id, app_version, aicore_version,
       dwg_core_version, runner_type, operation_class, provider_type,
       verification_status, delivery, rating, reason,
       count(*) AS answers, max(received_at) AS last_received_at
FROM public.ai_user_feedback
GROUP BY day, build_id, aicore_build_id, dwg_build_id, app_version, aicore_version,
         dwg_core_version, runner_type, operation_class, provider_type,
         verification_status, delivery, rating, reason;
REVOKE ALL ON public.v_ai_quality_dimensions_daily FROM PUBLIC;

CREATE OR REPLACE VIEW public.v_ai_feedback_changed_days AS
SELECT day, max(received_at) AS max_received_at
FROM public.ai_user_feedback
GROUP BY day;
REVOKE ALL ON public.v_ai_feedback_changed_days FROM PUBLIC;

CREATE OR REPLACE VIEW public.v_ai_model_quality_daily AS
SELECT
    day,
    build_id,
    model_tag,
    provider_type,
    operation_class,
    execution_mode,
    reasoning_effort,
    delivery,
    rating,
    reason,
    verification_status,
    outcome_signal,
    count(*) AS answers,
    count(*) FILTER (WHERE turn_ms > 0) AS timed_answers,
    COALESCE(sum(turn_ms), 0)::bigint AS sum_turn_ms,
    count(*) FILTER (WHERE ttft_ms > 0) AS ttft_answers,
    COALESCE(sum(ttft_ms), 0)::bigint AS sum_ttft_ms,
    COALESCE(sum(tool_calls), 0)::bigint AS sum_tool_calls,
    COALESCE(sum(tool_errors), 0)::bigint AS sum_tool_errors,
    COALESCE(max(max_gui_stall_ms), 0) AS peak_gui_stall_ms,
    max(received_at) AS last_received_at
FROM public.ai_user_feedback
GROUP BY day, build_id, model_tag, provider_type, operation_class,
         execution_mode, reasoning_effort, delivery, rating, reason,
         verification_status, outcome_signal;
REVOKE ALL ON public.v_ai_model_quality_daily FROM PUBLIC;

-- Admin-only Tier-2 incident inspector view (never granted to writers or public).
CREATE OR REPLACE VIEW public.v_ai_quality_incidents AS
SELECT
    f.answer_id,
    f.day,
    f.received_at,
    f.revision,
    f.build_id,
    f.aicore_build_id,
    f.operation_class,
    f.provider_type,
    f.runner_type,
    f.delivery,
    f.verification_status,
    f.rating,
    f.reason,
    d.user_login,
    d.model_id,
    d.execution_mode,
    d.reasoning_effort,
    d.project_id,
    d.plot_id,
    d.file_name,
    d.session_id,
    d.dlp_redacted,
    d.user_comment,
    d.prompt_excerpt,
    d.answer_excerpt,
    d.tool_trace,
    f.model_tag,
    f.outcome_signal,
    d.w7_run_id,
    d.turn_ms,
    d.ttft_ms,
    d.prompt_tokens,
    d.completion_tokens,
    d.compaction_count,
    d.max_gui_stall_ms
FROM public.ai_user_feedback f
JOIN public.ai_user_feedback_details d ON d.answer_id = f.answer_id;
REVOKE ALL ON public.v_ai_quality_incidents FROM PUBLIC;

CREATE OR REPLACE FUNCTION public.fn_ai_quality_feedback_v1(p jsonb)
RETURNS text LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    v_cfg public.ai_quality_config%ROWTYPE;
    old_row public.ai_user_feedback%ROWTYPE;
    item public.ai_user_feedback%ROWTYPE;
    v_actor_hash char(64);
    v_now timestamptz := pg_catalog.now();
    v_today date := (v_now AT TIME ZONE 'UTC')::date;
    v_rl_start timestamptz;
    v_rl_count integer;
    v_det jsonb := NULL;
    v_det_comment text := '';
    v_det_model text := '';
    v_det_exec text := '';
    v_det_reason_eff text := '';
    v_det_proj integer := 0;
    v_det_plot integer := 0;
    v_det_file text := '';
    v_det_sess text := '';
    v_det_dlp boolean := false;
    v_det_prompt text := '';
    v_det_answer text := '';
    v_det_trace jsonb := '[]'::jsonb;
    v_det_run_id text := '';
    v_det_turn_ms integer := 0;
    v_det_ttft_ms integer := 0;
    v_det_ptok integer := 0;
    v_det_ctok integer := 0;
    v_det_compact integer := 0;
    v_det_stall integer := 0;
    k text;
BEGIN
    SELECT * INTO v_cfg FROM public.ai_quality_config WHERE id = 1;
    IF NOT FOUND OR NOT v_cfg.feedback_enabled THEN
        RETURN 'disabled';
    END IF;

    IF p IS NULL OR pg_catalog.jsonb_typeof(p) <> 'object'
       OR pg_catalog.octet_length(p::text) > (CASE WHEN p ? 'incident_details' THEN 32768 ELSE 2560 END)
       OR (p - ARRAY['schema_version','revision','day','build_id','answer_id','delivery','rating','reason',
                  'aicore_build_id','dwg_build_id','app_version','aicore_version','dwg_core_version',
                  'runner_type','operation_class','provider_type','verification_status',
                  'model_tag','execution_mode','reasoning_effort','outcome_signal',
                  'turn_ms','ttft_ms','tool_calls','tool_errors','max_gui_stall_ms',
                  'incident_details']) <> '{}'::jsonb
       OR pg_catalog.jsonb_typeof(p->'schema_version') IS DISTINCT FROM 'number'
       OR (p->>'schema_version') IS DISTINCT FROM '1'
       OR pg_catalog.jsonb_typeof(p->'revision') IS DISTINCT FROM 'number'
       OR (p->>'revision') !~ '^[1-9][0-9]?$'
       OR (p->>'revision')::integer > 32 THEN
        RAISE EXCEPTION 'invalid feedback envelope';
    END IF;
    IF p ? 'incident_details' THEN
        v_det := p->'incident_details';
        IF pg_catalog.jsonb_typeof(v_det) <> 'object' OR
           (v_det - ARRAY['comment','model_id','execution_mode','reasoning_effort',
                          'project_id','plot_id','file_name','session_id',
                          'dlp_redacted','prompt_excerpt','answer_excerpt','tool_trace',
                          'w7_run_id','turn_ms','ttft_ms','prompt_tokens',
                          'completion_tokens','compaction_count','max_gui_stall_ms']) <> '{}'::jsonb THEN
            RAISE EXCEPTION 'invalid incident_details envelope';
        END IF;
        FOREACH k IN ARRAY ARRAY['comment','model_id','execution_mode','reasoning_effort',
                                 'file_name','session_id','prompt_excerpt','answer_excerpt','w7_run_id'] LOOP
            IF v_det ? k AND pg_catalog.jsonb_typeof(v_det->k) <> 'string' THEN
                RAISE EXCEPTION 'invalid incident_details string field';
            END IF;
        END LOOP;
        FOREACH k IN ARRAY ARRAY['project_id','plot_id','turn_ms','ttft_ms',
                                 'prompt_tokens','completion_tokens','compaction_count','max_gui_stall_ms'] LOOP
            IF v_det ? k AND (pg_catalog.jsonb_typeof(v_det->k) <> 'number' OR (v_det->>k) !~ '^[0-9]{1,10}$') THEN
                RAISE EXCEPTION 'invalid incident_details integer field';
            END IF;
        END LOOP;
        IF v_det ? 'dlp_redacted' AND pg_catalog.jsonb_typeof(v_det->'dlp_redacted') <> 'boolean' THEN
            RAISE EXCEPTION 'invalid incident_details boolean field';
        END IF;
        IF v_det ? 'tool_trace' AND (pg_catalog.jsonb_typeof(v_det->'tool_trace') <> 'array'
                                     OR pg_catalog.octet_length((v_det->'tool_trace')::text) > 16384) THEN
            RAISE EXCEPTION 'invalid incident_details tool_trace';
        END IF;
        v_det_comment    := pg_catalog.left(COALESCE(v_det->>'comment', ''), 2000);
        v_det_model      := pg_catalog.left(COALESCE(v_det->>'model_id', ''), 160);
        v_det_exec       := pg_catalog.left(COALESCE(v_det->>'execution_mode', ''), 32);
        v_det_reason_eff := pg_catalog.left(COALESCE(v_det->>'reasoning_effort', ''), 24);
        v_det_proj       := COALESCE((v_det->>'project_id')::integer, 0);
        v_det_plot       := COALESCE((v_det->>'plot_id')::integer, 0);
        v_det_file       := pg_catalog.left(COALESCE(v_det->>'file_name', ''), 260);
        v_det_sess       := pg_catalog.left(COALESCE(v_det->>'session_id', ''), 96);
        v_det_dlp        := COALESCE((v_det->>'dlp_redacted')::boolean, false);
        v_det_prompt     := pg_catalog.left(COALESCE(v_det->>'prompt_excerpt', ''), 4000);
        v_det_answer     := pg_catalog.left(COALESCE(v_det->>'answer_excerpt', ''), 4000);
        v_det_trace      := COALESCE(v_det->'tool_trace', '[]'::jsonb);
        v_det_run_id     := pg_catalog.left(COALESCE(v_det->>'w7_run_id', ''), 64);
        v_det_turn_ms    := COALESCE((v_det->>'turn_ms')::integer, 0);
        v_det_ttft_ms    := COALESCE((v_det->>'ttft_ms')::integer, 0);
        v_det_ptok       := COALESCE((v_det->>'prompt_tokens')::integer, 0);
        v_det_ctok       := COALESCE((v_det->>'completion_tokens')::integer, 0);
        v_det_compact    := COALESCE((v_det->>'compaction_count')::integer, 0);
        v_det_stall      := COALESCE((v_det->>'max_gui_stall_ms')::integer, 0);
    END IF;
    FOREACH k IN ARRAY ARRAY['day','build_id','answer_id','delivery','rating','reason'] LOOP
        IF pg_catalog.jsonb_typeof(p->k) IS DISTINCT FROM 'string' THEN
            RAISE EXCEPTION 'invalid feedback field type';
        END IF;
    END LOOP;
    FOREACH k IN ARRAY ARRAY['aicore_build_id','dwg_build_id','app_version','aicore_version',
                             'dwg_core_version','runner_type','operation_class','provider_type',
                             'verification_status','model_tag','execution_mode','reasoning_effort',
                             'outcome_signal'] LOOP
        IF p ? k AND (pg_catalog.jsonb_typeof(p->k) IS DISTINCT FROM 'string' OR
                      (p->>k) !~ '^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$') THEN
            RAISE EXCEPTION 'invalid optional feedback dimension';
        END IF;
    END LOOP;
    FOREACH k IN ARRAY ARRAY['turn_ms','ttft_ms','tool_calls','tool_errors','max_gui_stall_ms'] LOOP
        IF p ? k AND (pg_catalog.jsonb_typeof(p->k) <> 'number' OR
                      (p->>k) !~ '^[0-9]{1,9}$' OR (p->>k)::bigint > 86400000) THEN
            RAISE EXCEPTION 'invalid optional feedback metric';
        END IF;
    END LOOP;
    IF (p->>'answer_id') !~ '^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$'
       OR (p->>'day') !~ '^[0-9]{4}-[0-9]{2}-[0-9]{2}$'
       OR (p->>'build_id') !~ '^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$' THEN
        RAISE EXCEPTION 'invalid feedback dimension';
    END IF;

    item := pg_catalog.jsonb_populate_record(NULL::public.ai_user_feedback, p);
    item.aicore_build_id := COALESCE(NULLIF(item.aicore_build_id, ''), 'unknown');
    item.dwg_build_id := COALESCE(NULLIF(item.dwg_build_id, ''), 'unknown');
    item.app_version := COALESCE(NULLIF(item.app_version, ''), 'unknown');
    item.aicore_version := COALESCE(NULLIF(item.aicore_version, ''), 'unknown');
    item.dwg_core_version := COALESCE(NULLIF(item.dwg_core_version, ''), 'unknown');
    item.runner_type := COALESCE(NULLIF(item.runner_type, ''), 'unknown');
    item.operation_class := COALESCE(NULLIF(item.operation_class, ''), 'unknown');
    item.provider_type := COALESCE(NULLIF(item.provider_type, ''), 'unknown');
    item.verification_status := COALESCE(NULLIF(item.verification_status, ''), 'not_applicable');
    item.model_tag := pg_catalog.left(COALESCE(NULLIF(item.model_tag, ''), 'unknown'), 64);
    item.execution_mode := pg_catalog.left(COALESCE(NULLIF(item.execution_mode, ''), 'unknown'), 32);
    item.reasoning_effort := pg_catalog.left(COALESCE(NULLIF(item.reasoning_effort, ''), 'unknown'), 24);
    item.outcome_signal := COALESCE(NULLIF(item.outcome_signal, ''), 'none');
    item.turn_ms := COALESCE(item.turn_ms, 0);
    item.ttft_ms := COALESCE(item.ttft_ms, 0);
    item.tool_calls := COALESCE(item.tool_calls, 0);
    item.tool_errors := COALESCE(item.tool_errors, 0);
    item.max_gui_stall_ms := COALESCE(item.max_gui_stall_ms, 0);
    IF item.verification_status NOT IN ('verified','unverified','failed','not_applicable','unknown') THEN
        RAISE EXCEPTION 'invalid verification_status';
    END IF;
    IF item.outcome_signal NOT IN ('none','plan_staged','plan_approved','plan_discarded','plan_abandoned','artifact_opened','turn_undone') THEN
        RAISE EXCEPTION 'invalid outcome_signal';
    END IF;
    IF item.day < v_today - 31 OR item.day > v_today + 1 THEN
        RAISE EXCEPTION 'feedback day out of allowed window';
    END IF;
    IF item.delivery IS NULL OR item.delivery NOT IN ('answer','verified_delivery','draft','partial_result','error')
       OR item.rating IS NULL OR item.reason IS NULL
       OR NOT (
           (item.rating IN ('unrated','positive') AND item.reason = 'none') OR
           (item.rating = 'negative' AND item.reason IN
            ('incorrect','incomplete','missing_files','slow','freeze','misunderstood','other'))
       ) THEN
        RAISE EXCEPTION 'invalid feedback outcome';
    END IF;

    v_actor_hash := pg_catalog.encode(
        pg_catalog.sha256(
            pg_catalog.convert_to(
                session_user || ':' || pg_catalog.current_database() || ':' || v_cfg.org_id,
                'UTF8'
            )
        ),
        'hex'
    );

    -- Check existing row first so idempotent duplicates, stale retries, and conflicts
    -- never consume the caller's write rate limit.
    SELECT * INTO old_row FROM public.ai_user_feedback
     WHERE answer_id = item.answer_id FOR UPDATE;
    IF FOUND THEN
        IF old_row.actor_hash IS NOT NULL AND old_row.actor_hash <> v_actor_hash THEN
            RETURN 'conflict';
        END IF;
        IF (old_row.day, old_row.build_id, old_row.delivery) <>
           (item.day, item.build_id, item.delivery) THEN
            RETURN 'conflict';
        END IF;
        IF old_row.revision > item.revision THEN
            RETURN 'stale';
        END IF;
        IF old_row.revision = item.revision THEN
            IF (old_row.rating, old_row.reason, COALESCE(old_row.outcome_signal, 'none')) =
               (item.rating, item.reason, CASE WHEN p ? 'outcome_signal' THEN item.outcome_signal ELSE COALESCE(old_row.outcome_signal, 'none') END) THEN
                RETURN 'duplicate';
            END IF;
            RETURN 'conflict';
        END IF;
    END IF;

    -- Enforce per-actor 1-minute tumbling rate limit for new writes and newer revisions.
    INSERT INTO public.ai_quality_rate_limits (actor_hash, window_start, write_count)
    VALUES (v_actor_hash, v_now, 0)
    ON CONFLICT (actor_hash) DO NOTHING;

    SELECT window_start, write_count INTO v_rl_start, v_rl_count
      FROM public.ai_quality_rate_limits
     WHERE actor_hash = v_actor_hash
       FOR UPDATE;

    IF v_now - v_rl_start >= interval '1 minute' THEN
        UPDATE public.ai_quality_rate_limits
           SET window_start = v_now, write_count = 1
         WHERE actor_hash = v_actor_hash;
    ELSIF v_rl_count >= v_cfg.rate_limit_per_min THEN
        RETURN 'rate_limited';
    ELSE
        UPDATE public.ai_quality_rate_limits
           SET write_count = v_rl_count + 1
         WHERE actor_hash = v_actor_hash;
    END IF;

    IF old_row.answer_id IS NOT NULL THEN
        UPDATE public.ai_user_feedback
           SET revision = item.revision,
               rating = item.rating,
               reason = item.reason,
               outcome_signal = CASE WHEN p ? 'outcome_signal' THEN item.outcome_signal ELSE old_row.outcome_signal END,
               model_tag = CASE WHEN item.model_tag <> 'unknown' THEN item.model_tag ELSE old_row.model_tag END,
               execution_mode = CASE WHEN item.execution_mode <> 'unknown' THEN item.execution_mode ELSE old_row.execution_mode END,
               reasoning_effort = CASE WHEN item.reasoning_effort <> 'unknown' THEN item.reasoning_effort ELSE old_row.reasoning_effort END,
               turn_ms = CASE WHEN item.turn_ms > 0 THEN item.turn_ms ELSE old_row.turn_ms END,
               ttft_ms = CASE WHEN item.ttft_ms > 0 THEN item.ttft_ms ELSE old_row.ttft_ms END,
               tool_calls = CASE WHEN item.tool_calls > 0 THEN item.tool_calls ELSE old_row.tool_calls END,
               tool_errors = CASE WHEN item.tool_errors > 0 THEN item.tool_errors ELSE old_row.tool_errors END,
               max_gui_stall_ms = GREATEST(item.max_gui_stall_ms, old_row.max_gui_stall_ms),
               org_id = v_cfg.org_id,
               environment = v_cfg.environment,
               actor_hash = v_actor_hash,
               received_at = v_now
         WHERE answer_id = item.answer_id;
        IF v_cfg.allow_details AND v_det IS NOT NULL THEN
            INSERT INTO public.ai_user_feedback_details(
                answer_id, revision, updated_at, user_login, model_id, execution_mode,
                reasoning_effort, project_id, plot_id, file_name, session_id,
                dlp_redacted, user_comment, prompt_excerpt, answer_excerpt, tool_trace,
                w7_run_id, turn_ms, ttft_ms, prompt_tokens, completion_tokens, compaction_count, max_gui_stall_ms
            )
            VALUES (
                item.answer_id, item.revision, v_now, session_user, v_det_model, v_det_exec,
                v_det_reason_eff, v_det_proj, v_det_plot, v_det_file, v_det_sess,
                v_det_dlp, v_det_comment, v_det_prompt, v_det_answer, v_det_trace,
                v_det_run_id, v_det_turn_ms, v_det_ttft_ms, v_det_ptok, v_det_ctok, v_det_compact, v_det_stall
            )
            ON CONFLICT (answer_id) DO UPDATE SET
                revision = EXCLUDED.revision, updated_at = EXCLUDED.updated_at,
                user_login = EXCLUDED.user_login, model_id = EXCLUDED.model_id,
                execution_mode = EXCLUDED.execution_mode, reasoning_effort = EXCLUDED.reasoning_effort,
                project_id = EXCLUDED.project_id, plot_id = EXCLUDED.plot_id,
                file_name = EXCLUDED.file_name, session_id = EXCLUDED.session_id,
                dlp_redacted = EXCLUDED.dlp_redacted, user_comment = EXCLUDED.user_comment,
                prompt_excerpt = EXCLUDED.prompt_excerpt, answer_excerpt = EXCLUDED.answer_excerpt,
                tool_trace = EXCLUDED.tool_trace,
                w7_run_id = EXCLUDED.w7_run_id, turn_ms = EXCLUDED.turn_ms, ttft_ms = EXCLUDED.ttft_ms,
                prompt_tokens = EXCLUDED.prompt_tokens, completion_tokens = EXCLUDED.completion_tokens,
                compaction_count = EXCLUDED.compaction_count, max_gui_stall_ms = EXCLUDED.max_gui_stall_ms;
        ELSIF NOT v_cfg.allow_details OR item.rating <> 'negative' THEN
            DELETE FROM public.ai_user_feedback_details WHERE answer_id = item.answer_id;
        END IF;
        RETURN 'accepted';
    END IF;

    INSERT INTO public.ai_user_feedback(
        answer_id, revision, day, build_id, delivery, rating, reason,
        received_at, org_id, environment, actor_hash,
        aicore_build_id, dwg_build_id, app_version, aicore_version, dwg_core_version,
        runner_type, operation_class, provider_type, verification_status,
        model_tag, execution_mode, reasoning_effort, outcome_signal,
        turn_ms, ttft_ms, tool_calls, tool_errors, max_gui_stall_ms
    )
    VALUES (
        item.answer_id, item.revision, item.day, item.build_id, item.delivery, item.rating, item.reason,
        v_now, v_cfg.org_id, v_cfg.environment, v_actor_hash,
        item.aicore_build_id, item.dwg_build_id, item.app_version, item.aicore_version, item.dwg_core_version,
        item.runner_type, item.operation_class, item.provider_type, item.verification_status,
        item.model_tag, item.execution_mode, item.reasoning_effort, item.outcome_signal,
        item.turn_ms, item.ttft_ms, item.tool_calls, item.tool_errors, item.max_gui_stall_ms
    )
    ON CONFLICT (answer_id) DO NOTHING;
    IF FOUND THEN
        IF v_cfg.allow_details AND v_det IS NOT NULL THEN
            INSERT INTO public.ai_user_feedback_details(
                answer_id, revision, updated_at, user_login, model_id, execution_mode,
                reasoning_effort, project_id, plot_id, file_name, session_id,
                dlp_redacted, user_comment, prompt_excerpt, answer_excerpt, tool_trace,
                w7_run_id, turn_ms, ttft_ms, prompt_tokens, completion_tokens, compaction_count, max_gui_stall_ms
            )
            VALUES (
                item.answer_id, item.revision, v_now, session_user, v_det_model, v_det_exec,
                v_det_reason_eff, v_det_proj, v_det_plot, v_det_file, v_det_sess,
                v_det_dlp, v_det_comment, v_det_prompt, v_det_answer, v_det_trace,
                v_det_run_id, v_det_turn_ms, v_det_ttft_ms, v_det_ptok, v_det_ctok, v_det_compact, v_det_stall
            )
            ON CONFLICT (answer_id) DO UPDATE SET
                revision = EXCLUDED.revision, updated_at = EXCLUDED.updated_at,
                user_login = EXCLUDED.user_login, model_id = EXCLUDED.model_id,
                execution_mode = EXCLUDED.execution_mode, reasoning_effort = EXCLUDED.reasoning_effort,
                project_id = EXCLUDED.project_id, plot_id = EXCLUDED.plot_id,
                file_name = EXCLUDED.file_name, session_id = EXCLUDED.session_id,
                dlp_redacted = EXCLUDED.dlp_redacted, user_comment = EXCLUDED.user_comment,
                prompt_excerpt = EXCLUDED.prompt_excerpt, answer_excerpt = EXCLUDED.answer_excerpt,
                tool_trace = EXCLUDED.tool_trace,
                w7_run_id = EXCLUDED.w7_run_id, turn_ms = EXCLUDED.turn_ms, ttft_ms = EXCLUDED.ttft_ms,
                prompt_tokens = EXCLUDED.prompt_tokens, completion_tokens = EXCLUDED.completion_tokens,
                compaction_count = EXCLUDED.compaction_count, max_gui_stall_ms = EXCLUDED.max_gui_stall_ms;
        END IF;
        RETURN 'accepted';
    END IF;

    -- Concurrent insert race fallback: re-read and classify safely.
    SELECT * INTO STRICT old_row FROM public.ai_user_feedback
     WHERE answer_id = item.answer_id FOR UPDATE;
    IF old_row.actor_hash IS NOT NULL AND old_row.actor_hash <> v_actor_hash THEN
        RETURN 'conflict';
    END IF;
    IF (old_row.day, old_row.build_id, old_row.delivery) <>
       (item.day, item.build_id, item.delivery) THEN
        RETURN 'conflict';
    END IF;
    IF old_row.revision > item.revision THEN
        RETURN 'stale';
    END IF;
    IF old_row.revision = item.revision THEN
        IF (old_row.rating, old_row.reason, COALESCE(old_row.outcome_signal, 'none')) =
           (item.rating, item.reason, CASE WHEN p ? 'outcome_signal' THEN item.outcome_signal ELSE COALESCE(old_row.outcome_signal, 'none') END) THEN
            RETURN 'duplicate';
        END IF;
        RETURN 'conflict';
    END IF;
    UPDATE public.ai_user_feedback
       SET revision = item.revision,
           rating = item.rating,
           reason = item.reason,
           outcome_signal = CASE WHEN p ? 'outcome_signal' THEN item.outcome_signal ELSE old_row.outcome_signal END,
           model_tag = CASE WHEN item.model_tag <> 'unknown' THEN item.model_tag ELSE old_row.model_tag END,
           execution_mode = CASE WHEN item.execution_mode <> 'unknown' THEN item.execution_mode ELSE old_row.execution_mode END,
           reasoning_effort = CASE WHEN item.reasoning_effort <> 'unknown' THEN item.reasoning_effort ELSE old_row.reasoning_effort END,
           turn_ms = CASE WHEN item.turn_ms > 0 THEN item.turn_ms ELSE old_row.turn_ms END,
           ttft_ms = CASE WHEN item.ttft_ms > 0 THEN item.ttft_ms ELSE old_row.ttft_ms END,
           tool_calls = CASE WHEN item.tool_calls > 0 THEN item.tool_calls ELSE old_row.tool_calls END,
           tool_errors = CASE WHEN item.tool_errors > 0 THEN item.tool_errors ELSE old_row.tool_errors END,
           max_gui_stall_ms = GREATEST(item.max_gui_stall_ms, old_row.max_gui_stall_ms),
           org_id = v_cfg.org_id,
           environment = v_cfg.environment,
           actor_hash = v_actor_hash,
           received_at = v_now
     WHERE answer_id = item.answer_id;
    IF v_cfg.allow_details AND v_det IS NOT NULL THEN
        INSERT INTO public.ai_user_feedback_details(
            answer_id, revision, updated_at, user_login, model_id, execution_mode,
            reasoning_effort, project_id, plot_id, file_name, session_id,
            dlp_redacted, user_comment, prompt_excerpt, answer_excerpt, tool_trace,
            w7_run_id, turn_ms, ttft_ms, prompt_tokens, completion_tokens, compaction_count, max_gui_stall_ms
        )
        VALUES (
            item.answer_id, item.revision, v_now, session_user, v_det_model, v_det_exec,
            v_det_reason_eff, v_det_proj, v_det_plot, v_det_file, v_det_sess,
            v_det_dlp, v_det_comment, v_det_prompt, v_det_answer, v_det_trace,
            v_det_run_id, v_det_turn_ms, v_det_ttft_ms, v_det_ptok, v_det_ctok, v_det_compact, v_det_stall
        )
        ON CONFLICT (answer_id) DO UPDATE SET
            revision = EXCLUDED.revision, updated_at = EXCLUDED.updated_at,
            user_login = EXCLUDED.user_login, model_id = EXCLUDED.model_id,
            execution_mode = EXCLUDED.execution_mode, reasoning_effort = EXCLUDED.reasoning_effort,
            project_id = EXCLUDED.project_id, plot_id = EXCLUDED.plot_id,
            file_name = EXCLUDED.file_name, session_id = EXCLUDED.session_id,
            dlp_redacted = EXCLUDED.dlp_redacted, user_comment = EXCLUDED.user_comment,
            prompt_excerpt = EXCLUDED.prompt_excerpt, answer_excerpt = EXCLUDED.answer_excerpt,
            tool_trace = EXCLUDED.tool_trace,
            w7_run_id = EXCLUDED.w7_run_id, turn_ms = EXCLUDED.turn_ms, ttft_ms = EXCLUDED.ttft_ms,
            prompt_tokens = EXCLUDED.prompt_tokens, completion_tokens = EXCLUDED.completion_tokens,
            compaction_count = EXCLUDED.compaction_count, max_gui_stall_ms = EXCLUDED.max_gui_stall_ms;
    ELSIF NOT v_cfg.allow_details OR item.rating <> 'negative' THEN
        DELETE FROM public.ai_user_feedback_details WHERE answer_id = item.answer_id;
    END IF;
    RETURN 'accepted';
END;
$$;
REVOKE ALL ON FUNCTION public.fn_ai_quality_feedback_v1(jsonb) FROM PUBLIC;

CREATE OR REPLACE FUNCTION public.fn_ai_quality_purge_expired_v1()
RETURNS integer LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    v_retention integer;
    v_deleted integer := 0;
BEGIN
    SELECT retention_days INTO v_retention FROM public.ai_quality_config WHERE id = 1;
    IF NOT FOUND THEN
        RETURN 0;
    END IF;

    DELETE FROM public.ai_user_feedback
     WHERE received_at < pg_catalog.now() - pg_catalog.make_interval(days => v_retention);
    GET DIAGNOSTICS v_deleted = ROW_COUNT;

    DELETE FROM public.ai_quality_rate_limits
     WHERE window_start < pg_catalog.now() - interval '1 hour';

    RETURN v_deleted;
END;
$$;
REVOKE ALL ON FUNCTION public.fn_ai_quality_purge_expired_v1() FROM PUBLIC;

COMMIT;
