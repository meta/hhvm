(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *)

external mangle_class_name : string -> string = "hh_mangle_class_name"

external parse_int_literal : string -> int64 option = "hh_parse_int_literal"
