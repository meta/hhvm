<?hh

function loader_dynamic_name(string $name): string {
  return __hhvm_intrinsics\launder_value($name)."";
}

function loader_attempt(string $label, (function(): void) $operation): void {
  echo $label."\n";
  try {
    $operation();
    echo "ok\n";
  } catch (Throwable $exception) {
    echo "error: ".$exception->getMessage()."\n";
  }
}

<<__EntryPoint>>
function loader_paths_main(): void {
  require_once __DIR__."/enforced/Targets.inc.php";
  require_once __DIR__."/families/implicit/member/Target.inc.php";
  require_once __DIR__."/families/implicit/other/Target.inc.php";
  require_once __DIR__."/loader/Loader.inc.php";
  require_once __DIR__."/loader/TLoader.inc.php";
  require_once __DIR__."/loose/Helpers.inc.php";
  require_once __DIR__."/loose/LoaderFile.inc.php";
  require_once __DIR__."/loose/TNotLoader.inc.php";
  require_once __DIR__."/loose/LoaderTraitUser.inc.php";
  require_once __DIR__."/loader/NonLoaderTraitUser.inc.php";
  require_once __DIR__."/enforced/TOwnPackage.inc.php";
  require_once __DIR__."/loose/OwnPackageTraitUser.inc.php";

  set_error_handler((int $_errno, string $message) ==> {
    echo "notice: ".$message."\n";
    return true;
  });

  $target = loader_dynamic_name(nameof StrictEnforced\Target);
  $allowed = loader_dynamic_name(nameof StrictEnforced\Allowed);

  loader_attempt("loader:new", () ==> StrictLoader\new_instance($target));
  loader_attempt(
    "loader:new-constant-string",
    () ==> StrictLoader\new_constant_string(),
  );
  loader_attempt("loader:method", () ==> StrictLoader\static_method($target));
  loader_attempt(
    "loader:implicit-method",
    () ==> StrictLoader\static_method(
      loader_dynamic_name(nameof ImplicitMember\Target),
    ),
  );
  loader_attempt(
    "loader:classname",
    () ==> StrictLoader\classname_to_class($allowed),
  );
  loader_attempt(
    "loader:closure",
    () ==> StrictLoader\closure_classname_to_class($allowed),
  );
  loader_attempt(
    "loader:literal",
    () ==> StrictLoader\literal_classname_to_class(),
  );
  loader_attempt(
    "loader:dynamic-class-meth",
    () ==> StrictLoader\dynamic_class_meth($target),
  );
  loader_attempt(
    "loader:type-structure",
    () ==> StrictLoader\type_structure($target),
  );
  loader_attempt(
    "loader-file:classname",
    () ==> Loose\LoaderFile\classname_to_class($allowed),
  );
  loader_attempt(
    "loader-trait:outside-user",
    () ==> Loose\LoaderTraitUser::loaderTraitClassnameToClass($allowed),
  );
  loader_attempt(
    "outside-helper:called-by-loader",
    () ==> StrictLoader\via_outside_helper($allowed),
  );
  loader_attempt(
    "outside-closure:called-by-loader",
    () ==> StrictLoader\call(() ==> HH\classname_to_class($allowed)),
  );
  loader_attempt("outside:literal", () ==> {
    HH\classname_to_class(nameof StrictEnforced\Allowed);
  });
  loader_attempt(
    "outside-trait:loader-user",
    () ==> StrictLoader\NonLoaderTraitUser::nonLoaderTraitClassnameToClass(
      $allowed,
    ),
  );
  loader_attempt(
    "strict-trait:outside-user",
    () ==> Loose\OwnPackageTraitUser::ownPackageClassnameToClass($allowed),
  );
  loader_attempt(
    "implicit:other-member",
    () ==> ImplicitOther\load_member_target(),
  );
}
