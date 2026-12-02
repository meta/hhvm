# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the "hack" directory of this source tree.

from __future__ import annotations

import errno
import json
import os
import pty
import subprocess
from contextlib import ExitStack
from pathlib import Path

from hphp.hack.test.integration import common_tests, hh_paths, test_case


class StreamingDiagnosticsTest(test_case.TestCase[common_tests.CommonTestDriver]):
    @classmethod
    def get_test_driver(cls) -> common_tests.CommonTestDriver:
        return common_tests.CommonTestDriver()

    def setUp(self) -> None:
        super().setUp()
        Path(self.test_driver.repo_dir, "hh.conf").write_text(
            "use_mini_state=false\nmax_workers=2\nwarnings_default_all=true\n"
        )

    def run_client(
        self,
        args: list[str],
        *,
        stdout_tty: bool = False,
        stderr_tty: bool = False,
        env: dict[str, str] | None = None,
    ) -> tuple[str, str, int]:
        with ExitStack() as stack:
            terminals = {}
            for name, enabled in (("stdout", stdout_tty), ("stderr", stderr_tty)):
                if enabled:
                    master, slave = pty.openpty()
                    stack.callback(os.close, master)
                    stack.callback(os.close, slave)
                    terminals[name] = (master, slave)
            result = subprocess.run(
                [hh_paths.hh_client, *args, self.test_driver.repo_dir],
                stdin=subprocess.DEVNULL,
                stdout=terminals["stdout"][1] if stdout_tty else subprocess.PIPE,
                stderr=terminals["stderr"][1] if stderr_tty else subprocess.PIPE,
                env=dict(self.test_driver.test_env, **(env or {})),
                timeout=60,
            )
            outputs = {"stdout": result.stdout, "stderr": result.stderr}
            for name, (master, _slave) in terminals.items():
                os.set_blocking(master, False)
                chunks = []
                while True:
                    try:
                        chunk = os.read(master, 65536)
                        if not chunk:
                            break
                        chunks.append(chunk)
                    except BlockingIOError:
                        break
                    except OSError as error:
                        if error.errno != errno.EIO:
                            raise
                        break
                outputs[name] = b"".join(chunks)
            return (
                outputs["stdout"].decode(),
                outputs["stderr"].decode(),
                result.returncode,
            )

    def test_force_streaming_flag_keeps_existing_behavior(self) -> None:
        self.test_driver.start_hh_server()
        for args in (
            ["--error-format", "plain", "--config", "consume_streaming_errors=false"],
            ["--identify", "B", "--json"],
        ):
            with self.subTest(args=args):
                control = self.run_client(args)
                forced = self.run_client(["--force-streaming-diagnostics", *args])
                self.assertEqual(control, forced)
                self.assertEqual(0, forced[2], forced)

    def start_streaming_server(self) -> Path:
        Path(self.test_driver.repo_dir, "transport.php").write_text(
            "<?hh\n"
            "function warn(vec<int> $items): void { if (null !== $items) {} }\n"
            "function transport_error(): int { return 'wrong'; }\n"
        )
        self.test_driver.start_hh_server(
            args=["--config", "produce_streaming_errors=true"]
        )
        log = Path(self.run_client(["--client-logname"])[0].strip())
        Path(self.test_driver.repo_dir, "hh.conf").write_text(
            "use_mini_state=false\nmax_workers=2\nwarnings_default_all=true\nconsume_streaming_errors=true\n"
            "only_default_to_streaming_when_is_tty=true\n"
        )
        return log

    def run_client_with_transport(
        self,
        log: Path,
        args: list[str],
        *,
        stdout_tty: bool = False,
        env: dict[str, str] | None = None,
    ) -> tuple[str, str, int, bool]:
        offset = log.stat().st_size
        out, err, code = self.run_client(
            ["--show-spinner", "false", *args],
            stdout_tty=stdout_tty,
            stderr_tty=not stdout_tty,
            env={"SANDCASTLE_NEXUS": "/nonexistent", **(env or {})},
        )
        with log.open() as file:
            file.seek(offset)
            streaming = "Errors-file:" in file.read()
        return out, err, code, streaming

    def test_streaming_transport_selection(self) -> None:
        log = self.start_streaming_server()
        force = ["--force-streaming-diagnostics"]
        control = ["--config", "only_default_to_streaming_when_is_tty=false"]
        for args, tty, expected_streaming, expected_code in (
            ([], True, True, 2),
            (force, False, True, 2),
            (["--jsonl", *force], False, True, 2),
            (control, False, True, 2),
            ([], False, False, 2),
            (["--jsonl"], False, False, 2),
            (["--from", "test"], False, False, 2),
            ([*control, "--max-errors", "1"], False, True, 2),
            ([*control, "--jsonl", "--max-errors", "1"], False, True, 2),
            (["--max-errors", "1"], False, False, 2),
            (["--jsonl", "--max-errors", "1"], False, False, 2),
        ):
            with self.subTest(args=args, tty=tty):
                out, err, code, streaming = self.run_client_with_transport(
                    log, args, stdout_tty=tty
                )
                self.assertEqual(expected_streaming, streaming)
                self.assertEqual(expected_code, code, (out, err))
                if "--jsonl" in args and "--max-errors" in args:
                    summary = json.loads(out.splitlines()[-1])
                    self.assertEqual("summary", summary["kind"])
                    self.assertFalse(summary["passed"])
                    self.assertEqual(1, summary["error_count"])
                    self.assertEqual(1, summary["warning_count"])

    def test_force_streaming_preserves_safety_gates(self) -> None:
        log = self.start_streaming_server()
        nexus = Path(self.test_driver.repo_dir, "nexus")
        (nexus / "variables").mkdir(parents=True)
        (nexus / "variables" / "SANDCASTLE_ALIAS_NAME").write_text("test")
        force = ["--force-streaming-diagnostics"]
        consume_off = ["--config", "consume_streaming_errors=false"]
        for args, env, expected_streaming, expected_code in (
            (force, {}, True, 2),
            # --json exits 0 even when there are errors.
            ([*force, "--json"], {}, False, 0),
            ([*force, "--no-prechecked"], {}, False, 2),
            ([*force, *consume_off], {}, False, 2),
            (force, {"SANDCASTLE_NEXUS": str(nexus)}, False, 2),
        ):
            with self.subTest(args=args, env=env):
                out, err, code, streaming = self.run_client_with_transport(
                    log, args, env=env
                )
                self.assertEqual(expected_streaming, streaming)
                self.assertEqual(expected_code, code, (out, err))
