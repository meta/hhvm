# (c) Meta Platforms, Inc. and affiliates. Confidential and proprietary.

from __future__ import annotations

import os
import subprocess
import tempfile
import unittest
import uuid
from collections.abc import Sequence
from pathlib import Path


class AgentHelpLifecycleTest(unittest.TestCase):
    hh_client: str
    www: Path
    local_config: Path
    hh_tmp: Path
    environment: dict[str, str]
    help_text: str
    injected_text: str

    def setUp(self) -> None:
        # A minimal project supplies valid roots/files without starting hh_server.
        temporary_directory = tempfile.TemporaryDirectory(prefix="hh_agent_help_")
        self.addCleanup(temporary_directory.cleanup)
        root = Path(temporary_directory.name)
        self.www = root / "www"
        self.www.mkdir()
        (self.www / ".hhconfig").write_text("", encoding="utf-8")
        (self.www / "example.hack").write_text("", encoding="utf-8")
        (self.www / "files.txt").write_text("example.hack\n", encoding="utf-8")
        self.local_config = root / "local_config"
        self.local_config.mkdir()
        self.hh_tmp = root / "hh_tmp"
        self.hh_client = str(Path(os.environ["HH_CLIENT_PATH"]).resolve())
        # Keep child processes independent of the invoking agent. Inherited
        # fallback session IDs would invalidate no-session cases; an explicit
        # environment avoids duplicating the resolver's possible inputs.
        self.environment = {
            # The sandbox UID need not have a system login-name entry.
            "USER": os.environ.get("USER", "hh-agent-help-test"),
            "PATH": os.environ.get("PATH", os.defpath),
            "HH_TEST_MODE": "1",
            "HH_TMPDIR": str(self.hh_tmp),
            "HH_LOCALCONF_PATH": str(self.local_config),
        }
        # Use the client's own explicit output as the oracle for injected content.
        result = self._run(["--agent-help"], session_id=None)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual("", result.stderr)
        self.assertTrue(result.stdout, "Explicit agent help should produce output")
        self.assertFalse((self.hh_tmp / "agent_sessions").exists())
        self.help_text = result.stdout
        self.injected_text = (
            "\nNo hh --agent-help call was observed for this session, inlining below:\n"
            f"<content of hh --agent-help>\n{self.help_text}</content of hh --agent-help>\n"
        )

    def _run(
        self,
        arguments: Sequence[str],
        *,
        session_id: str | None,
        enabled: bool = True,
    ) -> subprocess.CompletedProcess[str]:
        # Early exits read hh.conf, so configure it before launching each client.
        (self.local_config / "hh.conf").write_text(
            f"inject_agent_help = {str(enabled).lower()}\n"
            "consume_streaming_errors = false\n",
            encoding="utf-8",
        )
        environment = dict(self.environment)
        if session_id is not None:
            environment["AGENT_SESSION_ID"] = session_id
        # Each process resolves and caches its session ID from the prepared env.
        return subprocess.run(
            [self.hh_client, *arguments],
            cwd=self.www,
            env=environment,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=30,
        )

    def _session_markers(
        self, session_id: str, filename_stem: str | None = None
    ) -> tuple[Path, Path]:
        directory = self.hh_tmp / "agent_sessions"
        stem = filename_stem or session_id
        return (directory / f"{stem}.requested", directory / f"{stem}.injected")

    def _run_and_assert_marker_refresh(
        self,
        arguments: Sequence[str],
        *,
        session_id: str,
        markers: Sequence[Path],
    ) -> subprocess.CompletedProcess[str]:
        # Old mtimes distinguish refreshing existing history from ignoring it.
        for marker in markers:
            os.utime(marker, ns=(1_000_000_000, 1_000_000_000))
        disabled = self._run(arguments, session_id=session_id, enabled=False)
        for marker in markers:
            self.assertEqual(1_000_000_000, marker.stat().st_mtime_ns)
        result = self._run(arguments, session_id=session_id)
        # Refreshing existing markers must preserve the command's ordinary result.
        self.assertEqual(disabled.returncode, result.returncode)
        self.assertEqual(disabled.stdout, result.stdout)
        for marker in markers:
            self.assertGreater(marker.stat().st_mtime_ns, 1_000_000_000)
        return result

    def _assert_injected(
        self,
        result: subprocess.CompletedProcess[str],
        session_id: str,
        *,
        filename_stem: str | None = None,
        at_end: bool = True,
    ) -> None:
        # Verify delivery on the correct stream before checking persisted history.
        self.assertEqual(0, result.stdout.count(self.help_text))
        self.assertEqual(1, result.stderr.count(self.help_text), result.stderr)
        self.assertEqual(1, result.stderr.count(self.injected_text), result.stderr)
        if at_end:
            self.assertTrue(result.stderr.endswith(self.injected_text), result.stderr)
        requested, injected = self._session_markers(session_id, filename_stem)
        self.assertFalse(requested.exists())
        self.assertEqual(b"", injected.read_bytes())

    def test_configured_checking_modes_inject_once(self) -> None:
        """Checking modes inject once across sequential calls and refresh the marker."""
        for mode in ([], ["--single", "example.hack"], ["--multi", "files.txt"]):
            with self.subTest(mode=mode):
                # The slash exercises sanitation as part of the ordinary lifecycle.
                unique_id = str(uuid.uuid4())
                session_id = f"agent/{unique_id}"
                filename_stem = f"agent%2F{unique_id}"
                arguments = [*mode, "--autostart-server", "false"]
                # Establish the checking result that adding guidance must preserve.
                baseline = self._run(arguments, session_id=None)
                result = self._run(arguments, session_id=session_id)
                self.assertNotEqual(0, result.returncode, result.stderr)
                self.assertIn("no hh_server running", result.stderr)
                self.assertNotIn("Server launched with", result.stderr)
                self.assertEqual(baseline.returncode, result.returncode)
                self.assertEqual(baseline.stdout, result.stdout)
                self._assert_injected(
                    result, session_id, filename_stem=filename_stem, at_end=False
                )
                # Configured injection precedes dispatch and its connection error.
                help_end = result.stderr.index(self.injected_text) + len(
                    self.injected_text
                )
                self.assertLessEqual(
                    help_end,
                    result.stderr.index("no hh_server running"),
                    result.stderr,
                )
                requested, injected = self._session_markers(session_id, filename_stem)
                # Contents are irrelevant: even a nonempty marker suppresses help.
                recorded = b"marker contents are not parsed\n"
                injected.write_bytes(recorded)
                repeated = self._run_and_assert_marker_refresh(
                    arguments, session_id=session_id, markers=[injected]
                )
                self.assertEqual(baseline.returncode, repeated.returncode)
                self.assertEqual(baseline.stdout, repeated.stdout)
                self.assertIn("no hh_server running", repeated.stderr)
                self.assertNotIn(self.help_text, repeated.stderr)
                self.assertFalse(requested.exists())
                self.assertEqual(recorded, injected.read_bytes())

    def test_named_caller_leaves_help_for_direct_call(self) -> None:
        """Named callers skip injection so a later direct call gets the help once."""
        session_id = str(uuid.uuid4())
        check = ["--autostart-server", "false"]
        caller = ["--from", "test-tool"]
        # Exercise normal dispatch and early exits after the caller was parsed.
        for arguments in (
            [*caller, *check],
            ["start", *caller, "--help"],
            [*caller, "--unknown-agent-help-test-option"],
        ):
            with self.subTest(arguments=arguments):
                result = self._run(arguments, session_id=session_id)
                self.assertNotIn(self.help_text, result.stdout + result.stderr)
                self.assertFalse((self.hh_tmp / "agent_sessions").exists())

        direct = self._run(check, session_id=session_id)
        self._assert_injected(direct, session_id, at_end=False)
        repeated = self._run(check, session_id=session_id)
        self.assertNotIn(self.help_text, repeated.stderr)

    def test_general_and_subcommand_help_inject(self) -> None:
        """Help exits before configuration still append agent guidance to stderr."""
        # These exercise Args' own help branch and the subcommand Arg.Help handler.
        for arguments in (["--help"], ["start", "--help"]):
            with self.subTest(arguments=arguments):
                session_id = str(uuid.uuid4())
                baseline = self._run(arguments, session_id=None)
                result = self._run(arguments, session_id=session_id)
                # Ordinary help remains unchanged; guidance is additional stderr.
                self.assertEqual(baseline.returncode, result.returncode)
                self.assertEqual(baseline.stdout, result.stdout)
                self.assertIn("Usage:", result.stdout + result.stderr)
                self._assert_injected(result, session_id)

    def test_explicit_help_suppresses_configured_and_early_injection(self) -> None:
        """Requests made while injection is disabled suppress later injection."""
        session_id = str(uuid.uuid4())
        # Explicit requests are recorded independently of the injection setting.
        disabled_explicit = self._run(
            ["--from", "test-tool", "--agent-help"],
            session_id=session_id,
            enabled=False,
        )
        self.assertEqual(0, disabled_explicit.returncode, disabled_explicit.stderr)
        self.assertEqual(self.help_text, disabled_explicit.stdout)
        self.assertEqual("", disabled_explicit.stderr)
        requested, injected = self._session_markers(session_id)
        self.assertEqual(b"", requested.read_bytes())
        self.assertFalse(injected.exists())
        # Both paths must honor and refresh the same persisted request.
        for arguments in (["--autostart-server", "false"], ["--help"]):
            with self.subTest(arguments=arguments):
                result = self._run_and_assert_marker_refresh(
                    arguments, session_id=session_id, markers=[requested]
                )
                self.assertNotIn(self.help_text, result.stdout + result.stderr)
                self.assertEqual(b"", requested.read_bytes())
                self.assertFalse(injected.exists())

        # Both markers can exist when explicit help follows an injection.
        # Both must stay alive, even though either one alone suppresses injection.
        injected.touch()
        result = self._run_and_assert_marker_refresh(
            ["--help"], session_id=session_id, markers=[requested, injected]
        )
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual("", result.stderr)
        # Explicit help refreshes both markers even when injection is disabled.
        for marker in (requested, injected):
            os.utime(marker, ns=(1_000_000_000, 1_000_000_000))
        explicit = self._run(["--agent-help"], session_id=session_id, enabled=False)
        self.assertEqual(0, explicit.returncode, explicit.stderr)
        self.assertEqual(self.help_text, explicit.stdout)
        self.assertEqual("", explicit.stderr)
        for marker in (requested, injected):
            self.assertGreater(marker.stat().st_mtime_ns, 1_000_000_000)
            self.assertEqual(b"", marker.read_bytes())

    def test_injection_requires_enabled_setting_and_session_id(self) -> None:
        """Help, error, and configured paths create no state if injection is ineligible."""
        # Independently remove each prerequisite, leaving the other enabled/present.
        for session_id, enabled in ((None, True), (str(uuid.uuid4()), False)):
            for arguments in (
                ["--help"],
                ["--unknown-agent-help-test-option"],
                ["--autostart-server", "false"],
            ):
                with self.subTest(session_id=session_id, arguments=arguments):
                    result = self._run(
                        arguments, session_id=session_id, enabled=enabled
                    )
                    self.assertNotIn(self.help_text, result.stdout + result.stderr)
                    # Neither missing IDs nor disabled injection should create a folder.
                    self.assertFalse((self.hh_tmp / "agent_sessions").exists())

    def test_metadata_flags_preserve_machine_output(self) -> None:
        """Version and path-only exits preserve output and create no session state."""
        flags = (
            ["--version"],
            ["--version", "--json"],
            ["--lock-file"],
            ["--logname"],
            ["--monitor-logname"],
            ["--client-logname"],
            ["--ide-logname"],
            ["--lsp-logname"],
        )
        for arguments in flags:
            with self.subTest(arguments=arguments):
                baseline = self._run(arguments, session_id=None)
                # An ID and enabled injection make an accidental hook observable.
                session_id = str(uuid.uuid4())
                result = self._run(arguments, session_id=session_id)
                self.assertEqual(0, result.returncode, result.stderr)
                self.assertEqual(baseline.returncode, result.returncode)
                self.assertEqual(baseline.stdout, result.stdout)
                self.assertEqual(baseline.stderr, result.stderr)
                self.assertNotIn(self.help_text, result.stdout + result.stderr)
                self.assertFalse((self.hh_tmp / "agent_sessions").exists())

    def test_raw_runtime_exit_preserves_diagnostics_after_injection(self) -> None:
        """Help is already shown before a raw runtime exit preserves its diagnostics."""
        # This missing file reaches runtime handling after normal config loading.
        arguments = ["--single", "missing.hack", "--autostart-server", "false"]
        baseline = self._run(arguments, session_id=None)
        session_id = str(uuid.uuid4())
        result = self._run(arguments, session_id=session_id)
        # Guidance must leave the original missing-file result and stdout intact.
        self.assertEqual(2, result.returncode)
        self.assertEqual(baseline.returncode, result.returncode)
        self.assertIn("File not found:", result.stdout)
        self.assertEqual(baseline.stdout, result.stdout)
        self._assert_injected(result, session_id, at_end=False)
