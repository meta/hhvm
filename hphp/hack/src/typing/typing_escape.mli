open Typing_defs
open Typing_env_types

type snapshot

type escaping_rigid_tvars

(** Whether removing exact refinements mentioning [generic_name] from an upper
    bound eliminates every occurrence. Returns false for non-recursive bounds. *)
val can_eliminate_recursive_bound : generic_name:string -> locl_ty -> bool

val snapshot_env : env -> snapshot

val escaping_from_snapshot :
  snapshot -> env -> string list -> escaping_rigid_tvars

val refresh_env_and_type :
  remove:escaping_rigid_tvars -> pos:Pos.t -> env -> locl_ty -> env * locl_ty

val with_expr_dep_cleanup :
  env -> (env -> env * locl_ty * 'a) -> env * locl_ty * 'a
