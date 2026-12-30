#!/usr/bin/env python3
"""
W7-5-01 / W7-5-04 Real Disposable PostgreSQL 12 Telemetry Test Suite.

Spins up a brand-new disposable PostgreSQL 12 cluster in a temporary directory
on a random free localhost port, runs Migration A & B + TEL-09, TEL-12, TEL-16,
TEL-19 checks against real role connections, and ALWAYS shuts down and cleans up
the temporary cluster in a finally block.

Zero external Python dependencies (stdlib only).
"""

from __future__ import annotations

import argparse
import copy
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path
from typing import Any

PG_BIN_DEFAULT = Path("C:/Program Files/PostgreSQL/12/bin")
REPO_ROOT = Path(__file__).resolve().parents[2]
MIGRATIONS_DIR = Path(__file__).resolve().parent / "migrations"
CONTRACTS_DIR = REPO_ROOT / "qa" / "contracts"


def make_pg_temp_dir(prefix: str = "w7_pg12_") -> Path:
    """Create a unique temp dir inheriting parent ACLs (Python 3.14 mkdtemp sets 0o700 ACLs that break PG12 initdb on Windows)."""
    base = Path(tempfile.gettempdir())
    for _ in range(32):
        cand = base / f"{prefix}{os.getpid()}_{uuid.uuid4().hex[:10]}"
        try:
            cand.mkdir(parents=True, exist_ok=False)
            return cand
        except FileExistsError:
            continue
    raise RuntimeError(f"Failed to create unique temp directory under {base}")


def find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def sql_lit(val: Any) -> str:
    if val is None:
        return "NULL"
    if isinstance(val, bool):
        return "TRUE" if val else "FALSE"
    if isinstance(val, int):
        return str(val)
    s = str(val).replace("'", "''")
    return f"'{s}'"


def sql_jsonb(obj: Any) -> str:
    raw = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).replace("'", "''")
    return f"'{raw}'::jsonb"


class DisposablePg12:
    def __init__(self, pg_bin: Path = PG_BIN_DEFAULT) -> None:
        self.pg_bin = pg_bin
        self.initdb = pg_bin / "initdb.exe"
        self.pg_ctl = pg_bin / "pg_ctl.exe"
        self.psql = pg_bin / "psql.exe"
        for exe in (self.initdb, self.pg_ctl, self.psql):
            if not exe.is_file():
                raise FileNotFoundError(f"PostgreSQL 12 binary not found: {exe}")
        self.port = find_free_port()
        self.tmp_dir = make_pg_temp_dir(prefix="w7_pg12_")
        self.data_dir = self.tmp_dir / "pgdata"
        self.log_file = self.tmp_dir / "pg.log"
        self.started = False

    def start(self) -> None:
        env = os.environ.copy()
        env["PGCLIENTENCODING"] = "UTF8"
        subprocess.run(
            [
                str(self.initdb),
                "-D", str(self.data_dir),
                "-U", "postgres",
                "-A", "trust",
                "-E", "UTF8",
                "--no-locale",
            ],
            check=True,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
        )
        # Ensure localhost-only trust auth for synthetic test roles
        pg_hba = self.data_dir / "pg_hba.conf"
        pg_hba.write_text(
            "host all all 127.0.0.1/32 trust\n"
            "host all all ::1/128 trust\n",
            encoding="utf-8",
        )
        # NOTE: On Windows, postgres.exe inherits pipe handles from pg_ctl.exe,
        # so capture_output=True / PIPE would hang waiting for EOF. Redirect to a file instead.
        start_out = self.tmp_dir / "pg_ctl_start.log"
        with start_out.open("wb") as fh:
            proc = subprocess.run(
                [
                    str(self.pg_ctl),
                    "-D", str(self.data_dir),
                    "-l", str(self.log_file),
                    "-o", f"-h 127.0.0.1 -p {self.port} -F",
                    "-w",
                    "start",
                ],
                stdin=subprocess.DEVNULL,
                stdout=fh,
                stderr=subprocess.STDOUT,
                env=env,
            )
        if proc.returncode != 0:
            msg = start_out.read_text(encoding="utf-8", errors="replace") if start_out.exists() else ""
            pg_log = self.log_file.read_text(encoding="utf-8", errors="replace") if self.log_file.exists() else ""
            raise RuntimeError(f"pg_ctl start failed (rc={proc.returncode}):\n{msg}\n{pg_log}")
        self.started = True

    def stop_and_cleanup(self) -> None:
        try:
            if self.started:
                subprocess.run(
                    [str(self.pg_ctl), "-D", str(self.data_dir), "-m", "immediate", "-w", "stop"],
                    check=False,
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                )
                self.started = False
        finally:
            # Brief retry on Windows for file handle release after immediate stop
            for _ in range(5):
                try:
                    if self.tmp_dir.exists():
                        shutil.rmtree(self.tmp_dir)
                    break
                except OSError:
                    time.sleep(0.2)

    def run_sql(
        self,
        sql: str,
        user: str = "postgres",
        dbname: str = "w7_telemetry_test",
        expect_error: bool = False,
    ) -> subprocess.CompletedProcess[str]:
        env = os.environ.copy()
        env["PGCLIENTENCODING"] = "UTF8"
        proc = subprocess.run(
            [
                str(self.psql),
                "-h", "127.0.0.1",
                "-p", str(self.port),
                "-U", user,
                "-d", dbname,
                "-X",
                "-q",
                "-v", "ON_ERROR_STOP=1",
                "-t", "-A",
                "-F", "|",
            ],
            input=sql,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
        )
        if expect_error:
            if proc.returncode == 0:
                raise AssertionError(
                    f"Expected SQL error as user={user}, but succeeded.\nSQL:\n{sql}\nOUT:\n{proc.stdout}"
                )
            return proc
        if proc.returncode != 0:
            raise AssertionError(
                f"SQL failed (rc={proc.returncode}) as user={user}.\nSQL:\n{sql}\nSTDERR:\n{proc.stderr}\nSTDOUT:\n{proc.stdout}"
            )
        return proc

    def run_file(self, path: Path, user: str = "w7_owner", dbname: str = "w7_telemetry_test") -> None:
        env = os.environ.copy()
        env["PGCLIENTENCODING"] = "UTF8"
        proc = subprocess.run(
            [
                str(self.psql),
                "-h", "127.0.0.1",
                "-p", str(self.port),
                "-U", user,
                "-d", dbname,
                "-X",
                "-q",
                "-v", "ON_ERROR_STOP=1",
                "-f", str(path),
            ],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
        )
        if proc.returncode != 0:
            raise AssertionError(
                f"SQL file {path.name} failed (rc={proc.returncode}) as user={user}.\nSTDERR:\n{proc.stderr}\nSTDOUT:\n{proc.stdout}"
            )


def build_ingest_anomaly_call(ev: dict[str, Any]) -> str:
    return (
        "SELECT event_id, status, reason, server_time_utc IS NOT NULL "
        "FROM public.fn_ai_ingest_runtime_anomaly_v1("
        f"{sql_lit(ev['event_id'])}::uuid, "
        f"{sql_lit(ev['schema_version'])}::smallint, "
        f"{sql_lit(ev['fingerprint_version'])}::smallint, "
        f"{sql_lit(ev['occurred_at'])}::timestamptz, "
        f"{sql_lit(ev['last_occurred_at'])}::timestamptz, "
        f"{sql_lit(ev['build_id'])}::varchar(64), "
        f"{sql_lit(ev['aicore_build_id'])}::varchar(64), "
        f"{sql_lit(ev['dwg_build_id'])}::varchar(64), "
        f"{sql_lit(ev['app_version'])}::varchar(48), "
        f"{sql_lit(ev['aicore_version'])}::varchar(48), "
        f"{sql_lit(ev['dwg_core_version'])}::varchar(48), "
        f"{sql_lit(ev['qt_version'])}::varchar(48), "
        f"{sql_lit(ev['environment'])}::varchar(12), "
        f"{sql_lit(ev['host_kind'])}::varchar(16), "
        f"{sql_lit(ev['installation_id'])}::uuid, "
        f"{sql_lit(ev['process_id'])}::uuid, "
        f"{sql_lit(ev['session_id'])}::uuid, "
        f"{sql_lit(ev['run_id'])}::uuid, "
        f"{sql_lit(ev['kind'])}::varchar(48), "
        f"{sql_lit(ev['severity'])}::smallint, "
        f"{sql_lit(ev['stage'])}::varchar(32), "
        f"{sql_lit(ev['runner_type'])}::varchar(32), "
        f"{sql_lit(ev['execution_mode'])}::varchar(32), "
        f"{sql_lit(ev['provider_type'])}::varchar(32), "
        f"{sql_lit(ev['tool_name'])}::varchar(96), "
        f"{sql_lit(ev['error_code'])}::varchar(64), "
        f"{sql_lit(ev['fingerprint'])}::char(64), "
        f"{sql_lit(ev['occurrence_count'])}::integer, "
        f"{sql_lit(ev['duration_ms'])}::bigint, "
        f"{sql_lit(ev['max_duration_ms'])}::bigint, "
        f"{sql_lit(ev['total_duration_ms'])}::bigint, "
        f"{sql_jsonb(ev['details'])}"
        ");"
    )


def parse_single_row(stdout: str) -> list[str]:
    lines = [ln.strip() for ln in stdout.splitlines() if ln.strip()]
    if len(lines) != 1:
        raise AssertionError(f"Expected 1 result row, got {len(lines)}: {lines!r}")
    return lines[0].split("|")


def run_suite(pg: DisposablePg12) -> dict[str, Any]:
    results: list[dict[str, Any]] = []

    def record(name: str, group: str, fn) -> None:
        t0 = time.monotonic()
        fn()
        dt_ms = round((time.monotonic() - t0) * 1000, 1)
        results.append({"name": name, "group": group, "status": "PASS", "duration_ms": dt_ms})
        print(f"  [PASS] {group} :: {name} ({dt_ms} ms)")

    # -------------------------------------------------------------------------
    # Setup: DB, synthetic roles, mock ai_audit_log / v_ai_audit_log
    # -------------------------------------------------------------------------
    pg.run_sql("CREATE DATABASE w7_telemetry_test;", user="postgres", dbname="postgres")
    pg.run_sql(
        """
        CREATE ROLE w7_owner    LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
        CREATE ROLE w7_sender   LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
        CREATE ROLE w7_diag     LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
        CREATE ROLE w7_exporter LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
        CREATE ROLE w7_nobody   LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;

        GRANT CONNECT ON DATABASE w7_telemetry_test TO w7_owner, w7_sender, w7_diag, w7_exporter, w7_nobody;
        REVOKE CREATE ON SCHEMA public FROM PUBLIC;
        GRANT USAGE, CREATE ON SCHEMA public TO w7_owner;
        GRANT USAGE ON SCHEMA public TO w7_sender, w7_diag, w7_exporter, w7_nobody;

        -- Mock security audit table/view owned by postgres (must remain untouched)
        CREATE TABLE public.ai_audit_log (
            id         bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
            event_type text NOT NULL,
            payload    text NOT NULL
        );
        INSERT INTO public.ai_audit_log (event_type, payload)
        VALUES ('security_policy_check', 'sentinel_audit_row_unchanged');
        CREATE VIEW public.v_ai_audit_log AS SELECT id, event_type, payload FROM public.ai_audit_log;
        REVOKE ALL ON TABLE public.ai_audit_log, public.v_ai_audit_log FROM PUBLIC;
        """,
        user="postgres",
    )

    mig_a = MIGRATIONS_DIR / "001_w7_runtime_anomalies.sql"
    mig_b = MIGRATIONS_DIR / "002_w7_runtime_metrics_daily.sql"
    vectors = json.loads((CONTRACTS_DIR / "fingerprint_test_vectors.json").read_text(encoding="utf-8"))["vectors"]
    valid_batch = json.loads((CONTRACTS_DIR / "samples" / "telemetry_batch_valid.json").read_text(encoding="utf-8"))
    neg_extra = json.loads((CONTRACTS_DIR / "samples" / "telemetry_event_invalid_extra_field.json").read_text(encoding="utf-8"))
    neg_oversize = json.loads((CONTRACTS_DIR / "samples" / "telemetry_event_invalid_oversize.json").read_text(encoding="utf-8"))
    metrics_sample = json.loads((CONTRACTS_DIR / "samples" / "metrics_delta_valid.json").read_text(encoding="utf-8"))

    # -------------------------------------------------------------------------
    # 1. Migration A standalone (BEFORE Migration B exists!) + Idempotency
    # -------------------------------------------------------------------------
    def test_migration_a_standalone_and_idempotent() -> None:
        pg.run_file(mig_a, user="w7_owner")
        # Grant Migration A least-privilege permissions
        pg.run_sql(
            """
            GRANT EXECUTE ON FUNCTION public.fn_ai_ingest_runtime_anomaly_v1(
                uuid, smallint, smallint, timestamptz, timestamptz,
                varchar, varchar, varchar, varchar, varchar, varchar, varchar,
                varchar, varchar, uuid, uuid, uuid, uuid,
                varchar, smallint, varchar, varchar, varchar, varchar,
                varchar, varchar, char, integer, bigint, bigint, bigint, jsonb
            ) TO w7_sender;
            GRANT SELECT ON TABLE public.v_ai_runtime_anomalies TO w7_diag;
            GRANT SELECT ON TABLE public.v_ai_runtime_anomalies_export TO w7_exporter;
            """,
            user="w7_owner",
        )
        # Verify Migration B tables do NOT exist yet
        cnt_b = parse_single_row(
            pg.run_sql(
                "SELECT count(*) FROM information_schema.tables "
                "WHERE table_schema='public' AND table_name='ai_runtime_metrics_daily';",
                user="w7_owner",
            ).stdout
        )[0]
        assert cnt_b == "0", f"Migration B table should not exist yet, got {cnt_b}"

        # Ingest first valid event while ONLY Migration A is installed
        ev0 = valid_batch["events"][0]
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(ev0), user="w7_sender").stdout)
        assert row[:3] == [ev0["event_id"], "accepted", "ok"], f"Unexpected ingest result: {row}"
        assert row[3] == "t", "server_time_utc must be non-null"

        # Re-apply Migration A (idempotency check)
        pg.run_file(mig_a, user="w7_owner")
        # Re-grant after CREATE OR REPLACE FUNCTION (PG preserves grants, verify row survived)
        cnt_a = parse_single_row(
            pg.run_sql("SELECT count(*) FROM public.v_ai_runtime_anomalies;", user="w7_diag").stdout
        )[0]
        assert cnt_a == "1", f"Expected 1 row after Migration A re-apply, got {cnt_a}"

    record("migration_a_standalone_and_idempotent", "MIGRATION", test_migration_a_standalone_and_idempotent)

    # -------------------------------------------------------------------------
    # 2. Fingerprint test vectors in PostgreSQL 12
    # -------------------------------------------------------------------------
    def test_fingerprint_vectors() -> None:
        for v in vectors:
            sql = (
                "SELECT public.fn_ai_compute_runtime_fingerprint_v1("
                f"{v['fingerprint_version']}::smallint, "
                f"{sql_lit(v['kind'])}, {sql_lit(v['stage'])}, {sql_lit(v['tool_name'])}, "
                f"{sql_lit(v['provider_type'])}, {sql_lit(v['error_code'])}, "
                f"{sql_lit(v['runner_type'])}, {sql_lit(v['execution_mode'])}"
                ");"
            )
            got = parse_single_row(pg.run_sql(sql, user="w7_owner").stdout)[0]
            assert got == v["expected_fingerprint"], (
                f"Fingerprint mismatch for {v['name']}: got {got}, expected {v['expected_fingerprint']}"
            )

    record("fingerprint_sha256_vectors", "CONTRACT", test_fingerprint_vectors)

    # -------------------------------------------------------------------------
    # 3. Migration B apply + Idempotency + least-privilege grants
    # -------------------------------------------------------------------------
    def test_migration_b_and_idempotent() -> None:
        pg.run_file(mig_b, user="w7_owner")
        pg.run_file(mig_b, user="w7_owner")  # Idempotent re-run
        pg.run_sql(
            """
            GRANT EXECUTE ON FUNCTION public.fn_ai_ingest_runtime_metrics_v1(smallint, uuid, jsonb) TO w7_sender;
            GRANT SELECT ON TABLE public.v_ai_runtime_metrics_daily TO w7_diag, w7_exporter;
            """,
            user="w7_owner",
        )

    record("migration_b_apply_and_idempotent", "MIGRATION", test_migration_b_and_idempotent)

    # -------------------------------------------------------------------------
    # 4. Valid 6-kind batch ingest
    # -------------------------------------------------------------------------
    def test_valid_batch_all_six_kinds() -> None:
        # ev[0] was already inserted in migration_a_standalone test -> duplicate; ev[1..5] -> accepted
        for idx, ev in enumerate(valid_batch["events"]):
            row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(ev), user="w7_sender").stdout)
            if idx == 0:
                assert row[:3] == [ev["event_id"], "duplicate", "idempotent_duplicate"], f"ev[0] got {row}"
            else:
                assert row[:3] == [ev["event_id"], "accepted", "ok"], f"ev[{idx}] got {row}"
        cnt = parse_single_row(
            pg.run_sql("SELECT count(*) FROM public.v_ai_runtime_anomalies;", user="w7_diag").stdout
        )[0]
        assert cnt == "6", f"Expected 6 rows in v_ai_runtime_anomalies, got {cnt}"

    record("ingest_all_six_valid_kinds", "CONTRACT", test_valid_batch_all_six_kinds)

    # -------------------------------------------------------------------------
    # 5. TEL-09: Privacy, secret markers, extra keys, >2048B, duration bounds, redacted export
    # -------------------------------------------------------------------------
    def test_tel09_privacy_and_validation() -> None:
        # 5a. Extra details key containing SECRET_MARKER_DO_NOT_LEAK -> invalid_details_key
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(neg_extra), user="w7_sender").stdout)
        assert row[:3] == [neg_extra["event_id"], "rejected", "invalid_details_key"], f"extra key got {row}"

        # 5b. Oversize details (>2048 bytes) -> details_too_large
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(neg_oversize), user="w7_sender").stdout)
        assert row[:3] == [neg_oversize["event_id"], "rejected", "details_too_large"], f"oversize got {row}"

        # 5c. Secret marker in details enum value & nested object -> invalid_details_key
        bad_enum = copy.deepcopy(valid_batch["events"][0])
        bad_enum["event_id"] = "cccccccc-cccc-4ccc-8ccc-ccccccccccc3"
        bad_enum["details"] = {"operation_class": "SECRET_SQL_SELECT_FROM_USERS", "recovered": True}
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(bad_enum), user="w7_sender").stdout)
        assert row[:3] == [bad_enum["event_id"], "rejected", "invalid_details_key"], f"bad enum got {row}"

        bad_nested = copy.deepcopy(valid_batch["events"][0])
        bad_nested["event_id"] = "cccccccc-cccc-4ccc-8ccc-ccccccccccc4"
        bad_nested["details"] = {"operation_class": "dwg_build", "clock_skew": {"nested": True}}
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(bad_nested), user="w7_sender").stdout)
        assert row[:3] == [bad_nested["event_id"], "rejected", "invalid_details_key"], f"nested got {row}"

        # 5d. Secret path / URL in tool_name -> invalid_schema
        bad_path = copy.deepcopy(valid_batch["events"][2])
        bad_path["event_id"] = "cccccccc-cccc-4ccc-8ccc-ccccccccccc5"
        bad_path["tool_name"] = "C:/Users/secret/project.dwg"
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(bad_path), user="w7_sender").stdout)
        assert row[:3] == [bad_path["event_id"], "rejected", "invalid_schema"], f"bad path got {row}"

        # 5e. Duration bounds violation (occ=1 with duration_ms != max_duration_ms)
        bad_dur = copy.deepcopy(valid_batch["events"][0])
        bad_dur["event_id"] = "cccccccc-cccc-4ccc-8ccc-ccccccccccc6"
        bad_dur["occurrence_count"] = 1
        bad_dur["duration_ms"] = 600
        bad_dur["max_duration_ms"] = 800
        bad_dur["total_duration_ms"] = 800
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(bad_dur), user="w7_sender").stdout)
        assert row[:3] == [bad_dur["event_id"], "rejected", "invalid_duration_bounds"], f"bad dur got {row}"

        # 5f. Verify ZERO secret markers exist anywhere in ai_runtime_anomalies
        leaked = parse_single_row(
            pg.run_sql(
                "SELECT count(*) FROM public.v_ai_runtime_anomalies WHERE details::text LIKE '%SECRET%';",
                user="w7_diag",
            ).stdout
        )[0]
        assert leaked == "0", f"Secret marker leaked into DB: {leaked}"

        # 5g. Redacted export view omits installation_id, process_id, session_id, run_id, details
        cols_out = pg.run_sql(
            "SELECT column_name FROM information_schema.columns "
            "WHERE table_schema='public' AND table_name='v_ai_runtime_anomalies_export' "
            "ORDER BY ordinal_position;",
            user="w7_exporter",
        ).stdout
        export_cols = {ln.strip() for ln in cols_out.splitlines() if ln.strip()}
        forbidden = {"installation_id", "process_id", "session_id", "run_id", "details"}
        assert export_cols.isdisjoint(forbidden), f"Export view leaked forbidden columns: {export_cols & forbidden}"
        assert {"event_id", "kind", "severity", "fingerprint", "occurrence_count"}.issubset(export_cols)

        # Ensure exporter can query rows and none of process_id/session_id/run_id UUIDs appear in output
        dump = pg.run_sql("SELECT * FROM public.v_ai_runtime_anomalies_export;", user="w7_exporter").stdout
        for sensitive_uuid in (
            "11111111-1111-4111-8111-111111111111",
            "22222222-2222-4222-8222-222222222222",
            "33333333-3333-4333-8333-333333333333",
        ):
            assert sensitive_uuid not in dump, f"Export dump leaked sensitive UUID {sensitive_uuid}"

    record("secret_markers_extra_keys_oversize_and_redacted_export", "TEL-09", test_tel09_privacy_and_validation)

    # -------------------------------------------------------------------------
    # 6. TEL-12: Duplicate ACK retry, payload conflict, mixed batch, metrics batch_id replay
    # -------------------------------------------------------------------------
    def test_tel12_idempotency_conflict_and_mixed_batch() -> None:
        # 6a. Duplicate ACK retry (identical payload -> duplicate)
        ev1 = valid_batch["events"][0]
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(ev1), user="w7_sender").stdout)
        assert row[:3] == [ev1["event_id"], "duplicate", "idempotent_duplicate"], f"dup retry got {row}"

        # 6b. Payload conflict (same event_id, changed occurrence_count -> rejected payload_conflict)
        ev2_conflict = copy.deepcopy(valid_batch["events"][1])
        ev2_conflict["occurrence_count"] = 99
        row = parse_single_row(pg.run_sql(build_ingest_anomaly_call(ev2_conflict), user="w7_sender").stdout)
        assert row[:3] == [ev2_conflict["event_id"], "rejected", "payload_conflict"], f"conflict got {row}"

        # Confirm original row was NOT mutated
        orig_occ = parse_single_row(
            pg.run_sql(
                f"SELECT occurrence_count FROM public.v_ai_runtime_anomalies WHERE event_id = {sql_lit(ev2_conflict['event_id'])}::uuid;",
                user="w7_diag",
            ).stdout
        )[0]
        assert orig_occ == "2", f"Original row was mutated on conflict! got occurrence_count={orig_occ}"

        # 6c. Mixed batch in one SQL transaction: duplicate + conflict + invalid_details_key + brand-new valid
        ev_new = copy.deepcopy(valid_batch["events"][0])
        ev_new["event_id"] = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaa7"
        mixed_sql = "\n".join([
            "BEGIN;",
            build_ingest_anomaly_call(ev1),
            build_ingest_anomaly_call(ev2_conflict),
            build_ingest_anomaly_call(neg_extra),
            build_ingest_anomaly_call(ev_new),
            "COMMIT;",
        ])
        out_lines = [
            ln.strip().split("|")
            for ln in pg.run_sql(mixed_sql, user="w7_sender").stdout.splitlines()
            if ln.strip()
        ]
        assert len(out_lines) == 4, f"Expected 4 mixed-batch rows, got {out_lines}"
        assert out_lines[0][:3] == [ev1["event_id"], "duplicate", "idempotent_duplicate"]
        assert out_lines[1][:3] == [ev2_conflict["event_id"], "rejected", "payload_conflict"]
        assert out_lines[2][:3] == [neg_extra["event_id"], "rejected", "invalid_details_key"]
        assert out_lines[3][:3] == [ev_new["event_id"], "accepted", "ok"]

        # Verify valid row persisted despite bad siblings in the same batch
        persisted = parse_single_row(
            pg.run_sql(
                f"SELECT count(*) FROM public.v_ai_runtime_anomalies WHERE event_id = {sql_lit(ev_new['event_id'])}::uuid;",
                user="w7_diag",
            ).stdout
        )[0]
        assert persisted == "1", "Valid event in mixed batch was dropped!"

        # 6d. Metrics batch_id replay idempotency + payload_conflict
        m_sql = (
            "SELECT batch_id, status, reason, applied_entries "
            "FROM public.fn_ai_ingest_runtime_metrics_v1("
            f"{metrics_sample['schema_version']}::smallint, "
            f"{sql_lit(metrics_sample['batch_id'])}::uuid, "
            f"{sql_jsonb(metrics_sample['entries'])}"
            ");"
        )
        r1 = parse_single_row(pg.run_sql(m_sql, user="w7_sender").stdout)
        assert r1 == [metrics_sample["batch_id"], "accepted", "ok", "2"], f"metrics first call got {r1}"

        r2 = parse_single_row(pg.run_sql(m_sql, user="w7_sender").stdout)
        assert r2 == [metrics_sample["batch_id"], "duplicate", "idempotent_duplicate", "0"], f"metrics replay got {r2}"

        # Same batch_id with modified payload -> rejected payload_conflict
        modified_entries = copy.deepcopy(metrics_sample["entries"])
        modified_entries[0]["completed"] = 11
        modified_entries[0]["succeeded"] = 9
        m_conflict_sql = (
            "SELECT batch_id, status, reason, applied_entries "
            "FROM public.fn_ai_ingest_runtime_metrics_v1("
            f"1::smallint, {sql_lit(metrics_sample['batch_id'])}::uuid, {sql_jsonb(modified_entries)});"
        )
        r3 = parse_single_row(pg.run_sql(m_conflict_sql, user="w7_sender").stdout)
        assert r3 == [metrics_sample["batch_id"], "rejected", "payload_conflict", "0"], f"metrics conflict got {r3}"

        # Confirm counter stayed at 10 (not doubled to 20, not modified to 11)
        completed_val = parse_single_row(
            pg.run_sql(
                "SELECT completed FROM public.v_ai_runtime_metrics_daily "
                "WHERE bucket_date='2026-12-28' AND unit='tool_attempt' AND tool_name='dwg_edit_session';",
                user="w7_diag",
            ).stdout
        )[0]
        assert completed_val == "10", f"Expected completed=10 after replay, got {completed_val}"

    record("duplicate_conflict_mixed_batch_and_metrics_replay", "TEL-12", test_tel12_idempotency_conflict_and_mixed_batch)

    # -------------------------------------------------------------------------
    # 7. TEL-16: Real role isolation & ai_audit_log / v_ai_audit_log untouched
    # -------------------------------------------------------------------------
    def test_tel16_role_isolation_and_audit_untouched() -> None:
        # w7_sender: CANNOT read/write base tables, views, or audit
        for stmt in (
            "SELECT count(*) FROM public.ai_runtime_anomalies;",
            "DELETE FROM public.ai_runtime_anomalies;",
            "UPDATE public.ai_runtime_anomalies SET occurrence_count = 99;",
            "INSERT INTO public.ai_runtime_anomalies (event_id) VALUES ('eeeeeeee-eeee-4eee-8eee-eeeeeeeeeee1');",
            "SELECT count(*) FROM public.v_ai_runtime_anomalies;",
            "SELECT count(*) FROM public.v_ai_runtime_anomalies_export;",
            "SELECT count(*) FROM public.ai_runtime_metrics_daily;",
            "SELECT count(*) FROM public.ai_runtime_metrics_batches;",
            "SELECT count(*) FROM public.v_ai_runtime_metrics_daily;",
            "SELECT count(*) FROM public.ai_audit_log;",
            "SELECT count(*) FROM public.v_ai_audit_log;",
        ):
            pg.run_sql(stmt, user="w7_sender", expect_error=True)

        # w7_diag: CAN read v_ai_runtime_anomalies & v_ai_runtime_metrics_daily; CANNOT read export or touch base tables or ingest
        assert int(parse_single_row(pg.run_sql("SELECT count(*) FROM public.v_ai_runtime_anomalies;", user="w7_diag").stdout)[0]) >= 6
        assert int(parse_single_row(pg.run_sql("SELECT count(*) FROM public.v_ai_runtime_metrics_daily;", user="w7_diag").stdout)[0]) >= 2
        for stmt in (
            "SELECT count(*) FROM public.ai_runtime_anomalies;",
            "DELETE FROM public.ai_runtime_anomalies;",
            "SELECT count(*) FROM public.v_ai_runtime_anomalies_export;",
            "SELECT count(*) FROM public.ai_runtime_metrics_daily;",
            "SELECT count(*) FROM public.ai_runtime_metrics_batches;",
            build_ingest_anomaly_call(valid_batch["events"][0]),
            "SELECT count(*) FROM public.ai_audit_log;",
        ):
            pg.run_sql(stmt, user="w7_diag", expect_error=True)

        # w7_exporter: CAN read v_ai_runtime_anomalies_export & v_ai_runtime_metrics_daily; CANNOT read full view, base tables, or ingest
        assert int(parse_single_row(pg.run_sql("SELECT count(*) FROM public.v_ai_runtime_anomalies_export;", user="w7_exporter").stdout)[0]) >= 6
        assert int(parse_single_row(pg.run_sql("SELECT count(*) FROM public.v_ai_runtime_metrics_daily;", user="w7_exporter").stdout)[0]) >= 2
        for stmt in (
            "SELECT count(*) FROM public.v_ai_runtime_anomalies;",
            "SELECT count(*) FROM public.ai_runtime_anomalies;",
            "SELECT count(*) FROM public.ai_runtime_metrics_daily;",
            build_ingest_anomaly_call(valid_batch["events"][0]),
            "SELECT count(*) FROM public.ai_audit_log;",
        ):
            pg.run_sql(stmt, user="w7_exporter", expect_error=True)

        # w7_nobody: DENIED everything
        for stmt in (
            "SELECT count(*) FROM public.ai_runtime_anomalies;",
            "SELECT count(*) FROM public.v_ai_runtime_anomalies;",
            "SELECT count(*) FROM public.v_ai_runtime_anomalies_export;",
            "SELECT count(*) FROM public.ai_runtime_metrics_daily;",
            "SELECT count(*) FROM public.v_ai_runtime_metrics_daily;",
            build_ingest_anomaly_call(valid_batch["events"][0]),
            "SELECT * FROM public.fn_ai_ingest_runtime_metrics_v1(1::smallint, 'dddddddd-dddd-4ddd-8ddd-ddddddddddd9'::uuid, '[]'::jsonb);",
            "SELECT count(*) FROM public.ai_audit_log;",
        ):
            pg.run_sql(stmt, user="w7_nobody", expect_error=True)

        # Verify ai_audit_log / v_ai_audit_log is 100% untouched
        audit_row = parse_single_row(
            pg.run_sql("SELECT count(*), min(event_type), min(payload) FROM public.v_ai_audit_log;", user="postgres").stdout
        )
        assert audit_row == ["1", "security_policy_check", "sentinel_audit_row_unchanged"], f"Audit log altered: {audit_row}"

    record("real_role_isolation_and_audit_non_interference", "TEL-16", test_tel16_role_isolation_and_audit_untouched)

    # -------------------------------------------------------------------------
    # 8. TEL-19: Metrics denominators across runner modes & day boundary + negative checks
    # -------------------------------------------------------------------------
    def test_tel19_denominators_runner_modes_and_day_boundary() -> None:
        base_entry = copy.deepcopy(metrics_sample["entries"][0])

        # Batch 2: additive delta on same key (2026-12-28, agent_runner) + legacy_chat + parallel_read + admission + next UTC day (2026-12-29)
        e_add = copy.deepcopy(base_entry)
        e_add.update({
            "completed": 5, "succeeded": 4, "technical_failed": 1, "cancelled": 0, "denied": 0, "unknown": 0,
            "timed_count": 5, "total_duration_ms": 2500, "max_duration_ms": 1800,
            "histogram_buckets": [1, 1, 1, 1, 1, 0, 0],
        })

        e_legacy = copy.deepcopy(base_entry)
        e_legacy.update({
            "runner_type": "legacy_chat", "execution_mode": "interactive",
            "completed": 4, "succeeded": 3, "technical_failed": 0, "cancelled": 1, "denied": 0, "unknown": 0,
            "timed_count": 3, "total_duration_ms": 900, "max_duration_ms": 400,
            "histogram_buckets": [1, 1, 1, 0, 0, 0, 0],
        })

        e_parallel = copy.deepcopy(base_entry)
        e_parallel.update({
            "runner_type": "parallel_read", "tool_name": "inspect_dwg",
            "completed": 6, "succeeded": 6, "technical_failed": 0, "cancelled": 0, "denied": 0, "unknown": 0,
            "timed_count": 6, "total_duration_ms": 1200, "max_duration_ms": 300,
            "histogram_buckets": [3, 3, 0, 0, 0, 0, 0],
        })

        e_admission = copy.deepcopy(base_entry)
        e_admission.update({
            "unit": "admission",
            "completed": 3, "succeeded": 1, "technical_failed": 0, "cancelled": 0, "denied": 2, "unknown": 0,
            "timed_count": 0, "total_duration_ms": 0, "max_duration_ms": 0,
            "histogram_buckets": [0, 0, 0, 0, 0, 0, 0],
        })

        e_next_day = copy.deepcopy(base_entry)
        e_next_day.update({
            "bucket_date": "2026-12-29",
            "completed": 7, "succeeded": 5, "technical_failed": 2, "cancelled": 0, "denied": 0, "unknown": 0,
            "timed_count": 7, "total_duration_ms": 3500, "max_duration_ms": 900,
            "histogram_buckets": [2, 2, 2, 1, 0, 0, 0],
        })

        batch2_id = "dddddddd-dddd-4ddd-8ddd-ddddddddddd2"
        r = parse_single_row(
            pg.run_sql(
                "SELECT batch_id, status, reason, applied_entries "
                "FROM public.fn_ai_ingest_runtime_metrics_v1("
                f"1::smallint, {sql_lit(batch2_id)}::uuid, {sql_jsonb([e_add, e_legacy, e_parallel, e_admission, e_next_day])});",
                user="w7_sender",
            ).stdout
        )
        assert r == [batch2_id, "accepted", "ok", "5"], f"batch2 got {r}"

        # Verify additive accumulation on 2026-12-28 agent_runner dwg_edit_session:
        # completed: 10+5=15, succeeded: 8+4=12, technical_failed: 1+1=2, cancelled: 1+0=1,
        # timed_count: 9+5=14, total_duration_ms: 4200+2500=6700, max_duration_ms: GREATEST(1100,1800)=1800,
        # histogram_buckets: [3,4,3,2,2,0,0]
        agg = parse_single_row(
            pg.run_sql(
                "SELECT completed, succeeded, technical_failed, cancelled, timed_count, "
                "total_duration_ms, max_duration_ms, histogram_buckets "
                "FROM public.v_ai_runtime_metrics_daily "
                "WHERE bucket_date='2026-12-28' AND runner_type='agent_runner' "
                "AND unit='tool_attempt' AND tool_name='dwg_edit_session';",
                user="w7_diag",
            ).stdout
        )
        assert agg == ["15", "12", "2", "1", "14", "6700", "1800", "{3,4,3,2,2,0,0}"], f"Unexpected agg: {agg}"

        # Verify day boundary separation (2026-12-28 vs 2026-12-29)
        day2 = parse_single_row(
            pg.run_sql(
                "SELECT completed, succeeded, technical_failed FROM public.v_ai_runtime_metrics_daily "
                "WHERE bucket_date='2026-12-29' AND runner_type='agent_runner' AND unit='tool_attempt';",
                user="w7_diag",
            ).stdout
        )
        assert day2 == ["7", "5", "2"], f"Unexpected day2: {day2}"

        # Negative checks:
        # 1) denied > 0 outside unit='admission' -> rejected
        bad_denied = copy.deepcopy(base_entry)
        bad_denied.update({"completed": 2, "succeeded": 1, "technical_failed": 0, "cancelled": 0, "denied": 1, "unknown": 0})
        r_bad1 = parse_single_row(
            pg.run_sql(
                "SELECT status, reason FROM public.fn_ai_ingest_runtime_metrics_v1("
                f"1::smallint, 'dddddddd-dddd-4ddd-8ddd-ddddddddddd3'::uuid, {sql_jsonb([bad_denied])});",
                user="w7_sender",
            ).stdout
        )
        assert r_bad1 == ["rejected", "invalid_schema"], f"bad_denied got {r_bad1}"

        # 2) completed != sum(outcomes) -> rejected
        bad_sum = copy.deepcopy(base_entry)
        bad_sum["completed"] = 999
        r_bad2 = parse_single_row(
            pg.run_sql(
                "SELECT status, reason FROM public.fn_ai_ingest_runtime_metrics_v1("
                f"1::smallint, 'dddddddd-dddd-4ddd-8ddd-ddddddddddd4'::uuid, {sql_jsonb([bad_sum])});",
                user="w7_sender",
            ).stdout
        )
        assert r_bad2 == ["rejected", "invalid_schema"], f"bad_sum got {r_bad2}"

        # 3) sum(histogram_buckets) != timed_count -> rejected
        bad_hist = copy.deepcopy(base_entry)
        bad_hist["timed_count"] = 99
        r_bad3 = parse_single_row(
            pg.run_sql(
                "SELECT status, reason FROM public.fn_ai_ingest_runtime_metrics_v1("
                f"1::smallint, 'dddddddd-dddd-4ddd-8ddd-ddddddddddd5'::uuid, {sql_jsonb([bad_hist])});",
                user="w7_sender",
            ).stdout
        )
        assert r_bad3 == ["rejected", "invalid_schema"], f"bad_hist got {r_bad3}"

    record("denominators_runner_modes_day_boundary_and_guards", "TEL-19", test_tel19_denominators_runner_modes_and_day_boundary)

    return {
        "schema_version": 1,
        "suite": "w7_pg_telemetry",
        "port": pg.port,
        "total": len(results),
        "passed": sum(1 for r in results if r["status"] == "PASS"),
        "failed": sum(1 for r in results if r["status"] != "PASS"),
        "tests": results,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Run W7 disposable PostgreSQL 12 telemetry test suite")
    parser.add_argument("--out-dir", type=Path, default=None, help="Optional directory to write JSON test report")
    parser.add_argument("--pg-bin", type=Path, default=PG_BIN_DEFAULT, help="Path to PostgreSQL 12 bin directory")
    args = parser.parse_args()

    pg = DisposablePg12(pg_bin=args.pg_bin)
    try:
        print(f"Starting disposable PostgreSQL 12 cluster on 127.0.0.1:{pg.port} (data={pg.data_dir})")
        pg.start()
        summary = run_suite(pg)
        if args.out_dir is not None:
            args.out_dir.mkdir(parents=True, exist_ok=True)
            out_path = args.out_dir / "pg_telemetry_results.json"
            out_path.write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
            print(f"Wrote report: {out_path}")
        print(f"PASS: W7 PostgreSQL 12 telemetry suite ({summary['passed']}/{summary['total']} passed)")
        return 0
    finally:
        pg.stop_and_cleanup()
        print("Stopped and cleaned up disposable PostgreSQL 12 cluster.")


if __name__ == "__main__":
    raise SystemExit(main())
