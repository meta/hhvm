(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

let prepare_client_startup () = ()

type fetch = {
  start_time: float;
  end_time: float;
}

let apply_qe_overrides ~silent:_ config = (config, [])

let enable_agent_error_format_exposure () = ()

let log_agent_error_format_exposure () = ()

let enable_only_default_to_streaming_when_is_tty_exposure ~set_on_command_line:_
    =
  ()

let log_only_default_to_streaming_when_is_tty_exposure ~has_diagnostics:_ = ()
