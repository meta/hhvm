# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the root directory of this source tree.

import contextlib
import io
import unittest
from unittest import mock

from pywatchman import watchman_diag


class WatchmanDiagTest(unittest.TestCase):
    @mock.patch.object(watchman_diag, "is_eden", return_value=False)
    @mock.patch.object(watchman_diag.os.path, "exists", return_value=False)
    @mock.patch.object(watchman_diag.subprocess, "call", return_value=0)
    def test_collect_non_eden_watch(
        self, process_call: mock.Mock, _exists: mock.Mock, _is_eden: mock.Mock
    ) -> None:
        for root in (
            "/repo",
            "/repo with spaces",
            "/repo-\u2603",
            "/repo; echo injected",
            "/repo$(echo injected)",
            "/repo'quoted",
        ):
            with self.subTest(root=root), contextlib.redirect_stdout(io.StringIO()):
                process_call.reset_mock()
                client = mock.Mock()
                client.query.return_value = {"config": {}}
                watchman_diag.collect_watch_info(client, root)

                client.query.assert_called_once_with("get-config", root)
                # FIXME: Repository path data must not be interpreted as shell syntax.
                self.assertEqual(
                    process_call.call_args_list,
                    [
                        mock.call("cd %s && hg sparse" % root, shell=True),
                        mock.call(["watchman", "debug-contenthash", root]),
                        mock.call(["watchman", "debug-symlink-target-cache", root]),
                        mock.call(["watchman", "debug-get-subscriptions", root]),
                        mock.call(["watchman", "debug-get-asserted-states", root]),
                    ],
                )

    @mock.patch.object(watchman_diag, "is_eden", return_value=True)
    @mock.patch.object(watchman_diag.os.path, "exists", return_value=False)
    @mock.patch.object(watchman_diag.subprocess, "call", return_value=0)
    def test_eden_watch_skips_sparse_and_cache_diagnostics(
        self, process_call: mock.Mock, _exists: mock.Mock, _is_eden: mock.Mock
    ) -> None:
        root = "/eden repo; echo injected"
        client = mock.Mock()
        client.query.return_value = {"config": {}}
        with contextlib.redirect_stdout(io.StringIO()):
            watchman_diag.collect_watch_info(client, root)

        client.query.assert_called_once_with("get-config", root)
        self.assertEqual(
            process_call.call_args_list,
            [
                mock.call(["watchman", "debug-get-subscriptions", root]),
                mock.call(["watchman", "debug-get-asserted-states", root]),
            ],
        )
