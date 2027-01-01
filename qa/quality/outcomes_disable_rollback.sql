-- W8 R1-03 rollback: disable feedback collection and remove API surface while
-- preserving all rows in public.ai_user_feedback and leaving unrelated objects intact.
BEGIN;

DO $$
BEGIN
    IF pg_catalog.to_regprocedure('public.fn_ai_quality_feedback_v1(jsonb)') IS NOT NULL THEN
        REVOKE ALL ON FUNCTION public.fn_ai_quality_feedback_v1(jsonb) FROM PUBLIC;
        DROP FUNCTION public.fn_ai_quality_feedback_v1(jsonb);
    END IF;

    IF pg_catalog.to_regclass('public.v_ai_quality_incidents') IS NOT NULL THEN
        REVOKE ALL ON public.v_ai_quality_incidents FROM PUBLIC;
        DROP VIEW public.v_ai_quality_incidents;
    END IF;

    IF pg_catalog.to_regclass('public.v_ai_model_quality_daily') IS NOT NULL THEN
        REVOKE ALL ON public.v_ai_model_quality_daily FROM PUBLIC;
        DROP VIEW public.v_ai_model_quality_daily;
    END IF;

    IF pg_catalog.to_regclass('public.v_ai_quality_dimensions_daily') IS NOT NULL THEN
        REVOKE ALL ON public.v_ai_quality_dimensions_daily FROM PUBLIC;
        DROP VIEW public.v_ai_quality_dimensions_daily;
    END IF;

    IF pg_catalog.to_regclass('public.v_ai_feedback_changed_days') IS NOT NULL THEN
        REVOKE ALL ON public.v_ai_feedback_changed_days FROM PUBLIC;
        DROP VIEW public.v_ai_feedback_changed_days;
    END IF;

    IF pg_catalog.to_regclass('public.v_ai_task_metrics_daily') IS NOT NULL THEN
        REVOKE ALL ON public.v_ai_task_metrics_daily FROM PUBLIC;
        DROP VIEW public.v_ai_task_metrics_daily;
    END IF;

    IF pg_catalog.to_regclass('public.ai_quality_config') IS NOT NULL THEN
        UPDATE public.ai_quality_config
           SET feedback_enabled = false,
               updated_at = pg_catalog.now()
         WHERE id = 1;
    END IF;
END;
$$;

COMMIT;
