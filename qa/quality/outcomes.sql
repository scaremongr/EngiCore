-- W8 R1-03, PG12+. Apply as a dedicated owner. Provision application grants separately.
BEGIN;

CREATE TABLE IF NOT EXISTS public.ai_quality_config (
    id smallint PRIMARY KEY DEFAULT 1 CHECK (id = 1),
    org_id varchar(64) NOT NULL DEFAULT 'default_test_org',
    environment varchar(12) NOT NULL DEFAULT 'test' CHECK (environment IN ('test','pilot','prod')),
    feedback_enabled boolean NOT NULL DEFAULT true,
    retention_days integer NOT NULL DEFAULT 90 CHECK (retention_days BETWEEN 7 AND 365),
    rate_limit_per_min integer NOT NULL DEFAULT 30 CHECK (rate_limit_per_min BETWEEN 1 AND 600),
    updated_at timestamptz NOT NULL DEFAULT now()
);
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
    k text;
BEGIN
    SELECT * INTO v_cfg FROM public.ai_quality_config WHERE id = 1;
    IF NOT FOUND OR NOT v_cfg.feedback_enabled OR v_cfg.environment = 'prod' THEN
        RETURN 'disabled';
    END IF;

    IF p IS NULL OR pg_catalog.jsonb_typeof(p) <> 'object' OR pg_catalog.octet_length(p::text) > 2048 OR
       (p - ARRAY['schema_version','revision','day','build_id','answer_id','delivery','rating','reason',
                  'aicore_build_id','dwg_build_id','app_version','aicore_version','dwg_core_version',
                  'runner_type','operation_class','provider_type','verification_status']) <> '{}'::jsonb
       OR pg_catalog.jsonb_typeof(p->'schema_version') IS DISTINCT FROM 'number'
       OR (p->>'schema_version') IS DISTINCT FROM '1'
       OR pg_catalog.jsonb_typeof(p->'revision') IS DISTINCT FROM 'number'
       OR (p->>'revision') !~ '^[1-9][0-9]?$'
       OR (p->>'revision')::integer > 32 THEN
        RAISE EXCEPTION 'invalid feedback envelope';
    END IF;
    FOREACH k IN ARRAY ARRAY['day','build_id','answer_id','delivery','rating','reason'] LOOP
        IF pg_catalog.jsonb_typeof(p->k) IS DISTINCT FROM 'string' THEN
            RAISE EXCEPTION 'invalid feedback field type';
        END IF;
    END LOOP;
    FOREACH k IN ARRAY ARRAY['aicore_build_id','dwg_build_id','app_version','aicore_version',
                             'dwg_core_version','runner_type','operation_class','provider_type',
                             'verification_status'] LOOP
        IF p ? k AND (pg_catalog.jsonb_typeof(p->k) IS DISTINCT FROM 'string' OR
                      (p->>k) !~ '^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$') THEN
            RAISE EXCEPTION 'invalid optional feedback dimension';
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
    IF item.verification_status NOT IN ('verified','unverified','failed','not_applicable','unknown') THEN
        RAISE EXCEPTION 'invalid verification_status';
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
            IF (old_row.rating, old_row.reason) = (item.rating, item.reason) THEN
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
               org_id = v_cfg.org_id,
               environment = v_cfg.environment,
               actor_hash = v_actor_hash,
               received_at = v_now
         WHERE answer_id = item.answer_id;
        RETURN 'accepted';
    END IF;

    INSERT INTO public.ai_user_feedback(
        answer_id, revision, day, build_id, delivery, rating, reason,
        received_at, org_id, environment, actor_hash,
        aicore_build_id, dwg_build_id, app_version, aicore_version, dwg_core_version,
        runner_type, operation_class, provider_type, verification_status
    )
    VALUES (
        item.answer_id, item.revision, item.day, item.build_id, item.delivery, item.rating, item.reason,
        v_now, v_cfg.org_id, v_cfg.environment, v_actor_hash,
        item.aicore_build_id, item.dwg_build_id, item.app_version, item.aicore_version, item.dwg_core_version,
        item.runner_type, item.operation_class, item.provider_type, item.verification_status
    )
    ON CONFLICT (answer_id) DO NOTHING;
    IF FOUND THEN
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
        IF (old_row.rating, old_row.reason) = (item.rating, item.reason) THEN
            RETURN 'duplicate';
        END IF;
        RETURN 'conflict';
    END IF;
    UPDATE public.ai_user_feedback
       SET revision = item.revision,
           rating = item.rating,
           reason = item.reason,
           org_id = v_cfg.org_id,
           environment = v_cfg.environment,
           actor_hash = v_actor_hash,
           received_at = v_now
     WHERE answer_id = item.answer_id;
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
