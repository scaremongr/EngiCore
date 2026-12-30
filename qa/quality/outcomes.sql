-- W8 pilot, PG12+. Apply as a dedicated owner. Provision application grants separately.
BEGIN;

CREATE TABLE IF NOT EXISTS public.ai_user_feedback (
    answer_id uuid PRIMARY KEY,
    revision integer NOT NULL CHECK (revision > 0),
    day date NOT NULL,
    build_id varchar(64) NOT NULL CHECK (build_id ~ '^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$'),
    delivery text NOT NULL CHECK (delivery IN ('answer','verified_delivery','draft','partial_result','error')),
    rating text NOT NULL,
    reason text NOT NULL,
    received_at timestamptz NOT NULL DEFAULT now(),
    CHECK ((rating IN ('unrated','positive') AND reason='none') OR
           (rating='negative' AND reason IN
            ('incorrect','incomplete','missing_files','slow','freeze','misunderstood','other')))
);
CREATE INDEX IF NOT EXISTS ix_ai_feedback_day ON public.ai_user_feedback(day,build_id);
REVOKE ALL ON public.ai_user_feedback FROM PUBLIC;

-- Feedback can change after the original day. Always use the last revision.
CREATE OR REPLACE VIEW public.v_ai_task_metrics_daily AS
SELECT day, build_id, delivery, rating, reason, count(*) AS answers
FROM public.ai_user_feedback
GROUP BY day, build_id, delivery, rating, reason;
REVOKE ALL ON public.v_ai_task_metrics_daily FROM PUBLIC;

CREATE OR REPLACE FUNCTION public.fn_ai_quality_feedback_v1(p jsonb)
RETURNS text LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    old_row public.ai_user_feedback%ROWTYPE;
    item public.ai_user_feedback%ROWTYPE;
    k text;
BEGIN
    IF p IS NULL OR jsonb_typeof(p) <> 'object' OR octet_length(p::text)>2048 OR
       (p - ARRAY['schema_version','revision','day','build_id','answer_id','delivery','rating','reason']) <> '{}'::jsonb
       OR jsonb_typeof(p->'schema_version') IS DISTINCT FROM 'number'
       OR (p->>'schema_version') IS DISTINCT FROM '1'
       OR jsonb_typeof(p->'revision') IS DISTINCT FROM 'number'
       OR (p->>'revision') !~ '^[1-9][0-9]{0,9}$' THEN
        RAISE EXCEPTION 'invalid feedback envelope';
    END IF;
    FOREACH k IN ARRAY ARRAY['day','build_id','answer_id','delivery','rating','reason'] LOOP
        IF jsonb_typeof(p->k) IS DISTINCT FROM 'string' THEN
            RAISE EXCEPTION 'invalid feedback field type';
        END IF;
    END LOOP;
    IF (p->>'answer_id') !~ '^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$'
       OR (p->>'day') !~ '^[0-9]{4}-[0-9]{2}-[0-9]{2}$'
       OR (p->>'build_id') !~ '^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$' THEN
        RAISE EXCEPTION 'invalid feedback dimension';
    END IF;
    item := jsonb_populate_record(NULL::public.ai_user_feedback, p);
    INSERT INTO public.ai_user_feedback(answer_id, revision, day, build_id, delivery, rating, reason)
    VALUES (item.answer_id, item.revision, item.day, item.build_id, item.delivery, item.rating, item.reason)
    ON CONFLICT (answer_id) DO NOTHING;
    IF FOUND THEN RETURN 'accepted'; END IF;

    SELECT * INTO STRICT old_row FROM public.ai_user_feedback
    WHERE answer_id=item.answer_id FOR UPDATE;
    IF (old_row.day, old_row.build_id, old_row.delivery) <>
       (item.day, item.build_id, item.delivery) THEN RETURN 'conflict'; END IF;
    IF old_row.revision > item.revision THEN RETURN 'stale'; END IF;
    IF old_row.revision = item.revision THEN
        IF (old_row.rating,old_row.reason) = (item.rating,item.reason) THEN
            RETURN 'duplicate';
        END IF;
        RETURN 'conflict';
    END IF;
    UPDATE public.ai_user_feedback
       SET revision=item.revision, rating=item.rating, reason=item.reason, received_at=now()
     WHERE answer_id=item.answer_id;
    RETURN 'accepted';
END;
$$;
REVOKE ALL ON FUNCTION public.fn_ai_quality_feedback_v1(jsonb) FROM PUBLIC;
COMMIT;
