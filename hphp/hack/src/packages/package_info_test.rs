// Copyright (c) Meta, Inc. and its affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

use std::path::Path;
use std::path::PathBuf;
use std::sync::LazyLock;

use regex::Regex;

use super::*;

pub static SRCDIR: LazyLock<PathBuf> =
    LazyLock::new(|| Path::new(file!()).parent().unwrap().to_path_buf());

#[test]
fn test_parsing_basic_file() {
    let test_path = SRCDIR.as_path().join("tests/package-1.toml");
    let info = PackageInfo::from_text(true, false, test_path.to_str().unwrap()).unwrap();
    assert!(info.errors.is_empty());

    let foo = &info.packages()["foo"];
    assert!(foo.includes.is_none());

    let bar = &info.packages()["bar"];
    assert_eq!(bar.includes.as_ref().unwrap()[0].get_ref(), "foo");

    let baz = &info.packages()["baz"];
    assert_eq!(baz.includes.as_ref().unwrap()[0].get_ref(), "foo");
    assert_eq!(baz.includes.as_ref().unwrap()[1].get_ref(), "bar");

    let my_prod = &info.deployments().unwrap()["my-prod"];
    assert_eq!(my_prod.packages.as_ref().unwrap()[0].get_ref(), "foo");
    assert_eq!(my_prod.packages.as_ref().unwrap()[1].get_ref(), "bar");
}

#[test]
fn test_contradictory_observability_flags() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-contradictory-flags.toml");
    let info = PackageInfo::from_text(true, false, test_path.to_str().unwrap()).unwrap();
    let errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();
    assert_eq!(
        errors,
        vec![String::from(
            "contradictory declares both enable_strict_isolation and \
             allow_deployed_packages_checking, which contradict each other"
        )]
    );
}

#[test]
fn test_dynamic_class_load_error_policy() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-dynamic-class-load-error.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();

    assert!(info.packages()["strict"].should_raise_dynamic_class_load_error());
    assert!(
        info.packages()["strict"]
            .raise_dynamic_class_load_error
            .is_none()
    );
    assert!(!info.packages()["notice"].should_raise_dynamic_class_load_error());
    assert!(info.packages()["explicit_error"].should_raise_dynamic_class_load_error());
    assert!(!info.packages()["default"].should_raise_dynamic_class_load_error());
    assert!(info.implicit_packages()["prototypes"].should_raise_dynamic_class_load_error());
    assert!(
        info.implicit_packages()["prototypes"]
            .raise_dynamic_class_load_error
            .is_none()
    );
    assert!(!info.implicit_packages()["notices"].should_raise_dynamic_class_load_error());
    assert!(info.implicit_packages()["explicit_errors"].should_raise_dynamic_class_load_error());
    assert_eq!(
        info.errors().iter().map(Error::msg).collect::<Vec<_>>(),
        vec!["Package invalid must enable strict isolation to raise dynamic class load errors"]
    );
}

#[test]
fn test_config_errors1() {
    let test_path = SRCDIR.as_path().join("tests/package-3.toml");
    let info = PackageInfo::from_text(true, false, test_path.to_str().unwrap()).unwrap();
    assert_eq!(info.errors.len(), 2);
    assert_eq!(info.errors[0].msg(), "Undefined package: baz");
    assert_eq!(info.errors[1].msg(), "Undefined package: baz");
}

#[test]
fn test_config_errors2() {
    let test_path = SRCDIR.as_path().join("tests/package-4.toml");
    let info = PackageInfo::from_text(true, false, test_path.to_str().unwrap()).unwrap();
    let errors = info
        .errors
        .iter()
        .map(|e| e.msg())
        .collect::<std::collections::HashSet<_>>();
    assert_eq!(
        errors,
        [
            String::from("my-prod must deploy all nested included packages. Missing e, g, h, i",),
            String::from("a must include all nested included packages. Missing c, d, e, f, g"),
            String::from("b must include all nested included packages. Missing a, e, f, g"),
            String::from("c must include all nested included packages. Missing b, d, f, g"),
            String::from("d must include all nested included packages. Missing f, g"),
            String::from("f must include all nested included packages. Missing g"),
            String::from("g must include all nested included packages. Missing f"),
            String::from("h must include all nested included packages. Missing i"),
            String::from("i must include all nested included packages. Missing j"),
            String::from("j must include all nested included packages. Missing h"),
        ]
        .iter()
        .cloned()
        .collect::<std::collections::HashSet<_>>()
    );
}

#[test]
fn test_config_internprod() {
    let test_path = SRCDIR.as_path().join("tests/package-internprod.toml");
    let info = PackageInfo::from_text(true, false, test_path.to_str().unwrap()).unwrap();
    let errors = info
        .errors
        .iter()
        .map(|e| e.msg())
        .collect::<std::collections::HashSet<_>>();
    eprintln!("{:?}", errors);
    assert_eq!(
        errors,
        [
            String::from("intern3 must soft-include all nested soft-included packages. Missing prod_pulled_from_intern"),
            String::from("prod3 must soft-deploy all nested soft-included packages. Missing prod_pulled_from_intern"),
        ]
        .iter()
        .cloned()
        .collect::<std::collections::HashSet<_>>()
    );
}

#[test]
fn test_soft() {
    let test_path = SRCDIR.as_path().join("tests/package-5.toml");
    let info = PackageInfo::from_text(true, false, test_path.to_str().unwrap()).unwrap();
    let c = &info.packages()["c"];
    let errors = info
        .errors
        .iter()
        .map(|e| e.msg())
        .collect::<std::collections::HashSet<_>>();
    assert_eq!(
        errors,
        [
            String::from("a must include all nested included packages. Missing c"),
            String::from("f must soft-deploy all nested soft-included packages. Missing b"),
            String::from("g must deploy all nested included packages. Missing c"),
        ]
        .iter()
        .cloned()
        .collect::<std::collections::HashSet<_>>()
    );

    assert_eq!(c.soft_includes.as_ref().unwrap()[0].get_ref(), "b");

    let d = &info.deployments().unwrap()["d"];
    assert_eq!(d.packages.as_ref().unwrap()[0].get_ref(), "c");
    assert_eq!(d.soft_packages.as_ref().unwrap()[0].get_ref(), "b");
}

#[test]
fn test_dependencies_of_standalone_soft_deployment_roots() {
    let test_path = SRCDIR.as_path().join("tests/package-soft-roots.toml");
    let info = PackageInfo::from_text_non_strict(true, test_path.to_str().unwrap()).unwrap();
    let mut errors = info.errors().iter().map(Error::msg).collect::<Vec<_>>();
    errors.sort();
    assert_eq!(
        errors,
        [
            "core_is_only_soft must deploy all nested included packages. Missing core",
            "implicit_deployments.family must deploy all nested included packages. Missing core",
            "soft_only must deploy all nested included packages. Missing core",
            "soft_only must soft-deploy all nested soft-included packages. Missing telemetry",
        ]
    );
}

#[test]
fn test_include_paths1() {
    let test_path = SRCDIR.as_path().join("tests/package-6.toml");
    let info = PackageInfo::from_text(true, false, test_path.to_str().unwrap()).unwrap();
    let included_dirs = info.packages()["foo"].include_paths.as_ref().unwrap();
    assert_eq!(included_dirs.len(), 2);
    assert!(
        Regex::new("doesnotexist.php")
            .unwrap()
            .is_match(included_dirs[1].get_ref())
    );
    assert!(
        Regex::new("doesnotexist/")
            .unwrap()
            .is_match(included_dirs[0].get_ref())
    );
}

#[test]
fn test_include_paths_error() {
    let test_path = SRCDIR.as_path().join("tests/package-6.toml");
    let info = PackageInfo::from_text(true, false, test_path.to_str().unwrap()).unwrap();

    let errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();

    assert_eq!(errors.len(), 9);

    let expected = [
        String::from(
            "include_path * is malformed: paths must start with // and cannot include ./ or ../, directories must end with /",
        ),
        String::from(r#"include_path doesnotexist.php does not exist"#),
        String::from(
            "include_path bar is malformed: paths must start with // and cannot include ./ or ../, directories must end with /",
        ),
        String::from(
            "include_path bar/ is malformed: paths must start with // and cannot include ./ or ../, directories must end with /",
        ),
    ];

    assert!(expected[0] == errors[7]);
    assert!(Regex::new(&expected[1]).unwrap().is_match(&errors[0]));
    assert!(expected[2] == errors[2]);
    assert!(expected[3] == errors[5]);
}

#[test]
fn test_include_paths_non_strict() {
    let test_path = SRCDIR.as_path().join("tests/package-6.toml");
    let info = PackageInfo::from_text(false, false, test_path.to_str().unwrap()).unwrap();
    let errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();
    assert!(errors.len() == 3);
    // with non-strict PackageInfo parsing only "malformed path" errors should be generated
    let expected = Regex::new(r#".*malformed.*"#).unwrap();
    let filtered_errors = errors.iter().filter(|x| !expected.is_match(x));
    assert!(filtered_errors.count() == 0);
}

#[test]
fn test_include_paths_error_2() {
    let test_path = SRCDIR.as_path().join("tests/package-7.toml");
    let info = PackageInfo::from_text(false, false, test_path.to_str().unwrap()).unwrap();
    let errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();
    let expected = [
        String::from(
            "include_path //doesnotexist/./bar/ is malformed: paths must start with // and cannot include ./ or ../, directories must end with /",
        ),
        String::from(
            "include_path //doesnotexist/../bar/ is malformed: paths must start with // and cannot include ./ or ../, directories must end with /",
        ),
    ];
    assert!(errors[0] == expected[0]);
    assert!(errors[1] == expected[1]);
}

#[test]
fn test_include_paths_is_reverse_sorted_in_package() {
    let test_path = SRCDIR.as_path().join("tests/package-8.toml");
    let info = PackageInfo::from_text(false, false, test_path.to_str().unwrap()).unwrap();
    let baz = &info.packages()["baz"];
    let include_paths = &baz.include_paths.as_ref().unwrap();
    assert!(include_paths[0].get_ref().ends_with("longest/"));
    assert!(include_paths[1].get_ref().ends_with("longer/"));
    assert!(include_paths[2].get_ref().ends_with("long/"));
}

#[test]
fn test_no_duplicate_include_paths() {
    let test_path = SRCDIR.as_path().join("tests/package-9.toml");
    let info = PackageInfo::from_text(false, false, test_path.to_str().unwrap()).unwrap();
    let errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();
    let expected = [
        String::from("This include_path can only be used in one package: path/to/longest/"),
        String::from("This include_path can only be used in one package: path/to/long/"),
    ];
    assert!(errors[0] == expected[0]);
    assert!(errors[1] == expected[1]);
}

#[test]
fn test_implicit_packages_basic() {
    let test_path = SRCDIR.as_path().join("tests/package-implicit.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert!(
        info.errors().is_empty(),
        "unexpected errors: {:?}",
        info.errors().iter().map(|e| e.msg()).collect::<Vec<_>>()
    );
    // The family is recorded but NOT expanded into per-directory packages:
    // no member entry appears in the package map at parse time.
    assert!(info.packages().get("prototypes.foo").is_none());
    let fam = &info.implicit_packages()["prototypes"];
    // `path` is normalized to the leading-`//`-stripped form, like include_paths.
    assert_eq!(fam.path.get_ref(), "www/prototypes/");
    assert_eq!(fam.includes.as_ref().unwrap()[0].get_ref(), "intern");
    assert_eq!(info.include_path_to_package_map().len(), 2);
    assert_eq!(info.include_path_to_package_map()[0].0, "www/prototypes/");
    assert!(matches!(
        &info.include_path_to_package_map()[0].1,
        PackageOrImplicitPackage::ImplicitPackage(name, _) if name.get_ref() == "prototypes"
    ));
    assert_eq!(info.include_path_to_package_map()[1].0, "www/");
    assert!(matches!(
        &info.include_path_to_package_map()[1].1,
        PackageOrImplicitPackage::Package(name, _) if name.get_ref() == "intern"
    ));
}

#[test]
fn test_implicit_packages_validation_errors() {
    let test_path = SRCDIR.as_path().join("tests/package-implicit-bad.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    // Sorted rather than in emission order, so reordering the checks does
    // not churn the test -- but a Vec, not a set, so a check that fires
    // twice for one problem still shows up as a duplicate.
    let mut errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();
    errors.sort();
    assert_eq!(
        errors,
        vec![
            String::from(
                "implicit_packages family www_pkg collides with package www_pkg (a family name may not equal or be a prefix of a package name)",
            ),
            String::from(
                "implicit_packages path //www/prototypes/ conflicts with include_path //www/prototypes/shared/ of package www_pkg; explicit package paths cannot be nested under a family, and family paths cannot overlap",
            ),
            String::from(
                "implicit_packages.www_pkg must not specify include_paths: the include paths are derived from its path",
            ),
        ]
    );
}

#[test]
fn test_implicit_family_malformed_path() {
    // A family whose `path` is malformed is reported once and dropped, so it
    // contributes nothing to the later checks: the first family's path is a
    // prefix of `www_pkg`'s include_path, yet the disjointness check does not
    // fire.
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-malformed.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    let errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();
    let malformed = |p: &str| {
        format!(
            "include_path {} is malformed: paths must start with // and cannot include ./ or ../, directories must end with /",
            p
        )
    };
    assert_eq!(
        errors,
        vec![
            malformed("www/prototypes/"),
            malformed("//www/prototypes"),
            malformed("//www/./prototypes/"),
        ]
    );
    // Every family was dropped, so nothing is carried downstream.
    assert!(info.implicit_packages().is_empty());
    assert_eq!(info.include_path_to_package_map().len(), 1);
}

#[test]
fn test_implicit_family_strict_path_validation() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-strict-paths.toml");
    let info = PackageInfo::from_text(true, true, test_path.to_str().unwrap()).unwrap();
    let errors = info
        .errors
        .iter()
        .map(|error| error.msg())
        .collect::<Vec<_>>();

    assert_eq!(
        errors,
        vec![
            String::from("include_path missing-family-root/ does not exist"),
            String::from("package path //package-implicit.toml/ must be a directory"),
        ]
    );
    assert_eq!(
        info.implicit_packages()
            .keys()
            .map(|name| name.get_ref().as_str())
            .collect::<Vec<_>>(),
        vec!["root"]
    );
}

#[test]
fn test_implicit_member_strict_path_validation() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-strict-members.toml");

    let non_strict = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert!(
        !non_strict
            .errors()
            .iter()
            .any(|error| matches!(error, Error::ImplicitMemberDoesNotExist { .. })),
        "non-strict parsing must not validate implicit member paths"
    );

    let strict = PackageInfo::from_text(true, true, test_path.to_str().unwrap()).unwrap();
    let mut errors = strict
        .errors()
        .iter()
        .filter(|error| matches!(error, Error::ImplicitMemberDoesNotExist { .. }))
        .map(|error| error.msg())
        .collect::<Vec<_>>();
    errors.sort();
    assert_eq!(
        errors,
        vec![
            String::from(
                "Implicit package member family.missing_deployment does not exist at //strict-members/missing_deployment/",
            ),
            String::from(
                "Implicit package member family.missing_family does not exist at //strict-members/missing_family/",
            ),
            String::from(
                "Implicit package member family.missing_family_soft does not exist at //strict-members/missing_family_soft/",
            ),
            String::from(
                "Implicit package member family.missing_package does not exist at //strict-members/missing_package/",
            ),
            String::from(
                "Implicit package member family.missing_soft_deployment does not exist at //strict-members/missing_soft_deployment/",
            ),
            String::from(
                "Implicit package member family.missing_soft_template does not exist at //strict-members/missing_soft_template/",
            ),
            String::from(
                "Implicit package member family.missing_template does not exist at //strict-members/missing_template/",
            ),
        ]
    );
}

#[test]
fn test_implicit_packages_disabled() {
    // With the feature gated off (the default), an [implicit_packages]
    // stanza is ignored and the family is not processed.
    let test_path = SRCDIR.as_path().join("tests/package-implicit.toml");
    let info = PackageInfo::from_text(false, false, test_path.to_str().unwrap()).unwrap();
    assert!(info.errors().is_empty());
    // The family is dropped, so nothing is carried downstream.
    assert!(info.implicit_packages().is_empty());
    // Ignoring the stanza is otherwise inert: the declared package still
    // parses, and the family does not leak in as a regular package.
    assert_eq!(
        info.packages()
            .keys()
            .map(|k| k.get_ref().as_str())
            .collect::<Vec<_>>(),
        vec!["intern"]
    );
}

#[test]
fn test_implicit_family_vs_family_overlap() {
    // Two families whose paths are prefix-related must be rejected, else a
    // file under the overlap would have order-dependent membership.
    let test_path = SRCDIR.as_path().join("tests/package-implicit-overlap.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    let errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();
    assert_eq!(
        errors,
        vec![String::from(
            "implicit_packages path //www/prototypes/sub/ conflicts with path //www/prototypes/ of implicit_packages family prototypes; explicit package paths cannot be nested under a family, and family paths cannot overlap",
        )]
    );
}

#[test]
fn test_implicit_deployment_closure() {
    // A deployment may name a family (expands to all members) or an
    // individual member `F.D`; both normalize to the family `F` for the
    // transitive-closure check, so deploying it together with its hard
    // include `intern` is complete.
    let test_path = SRCDIR.as_path().join("tests/package-implicit-deploy.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert!(
        info.errors().is_empty(),
        "unexpected errors: {:?}",
        info.errors().iter().map(|e| e.msg()).collect::<Vec<_>>()
    );
}

#[test]
fn test_implicit_family_references_must_be_defined() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-undefined-include.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert_eq!(
        info.errors()
            .iter()
            .map(|error| error.msg())
            .collect::<Vec<_>>(),
        vec![
            "Undefined package: missing_hard",
            "Undefined package: missing_soft",
        ]
    );
}

#[test]
fn test_implicit_member_references() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-member-reference.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert!(
        info.errors().is_empty(),
        "unexpected errors: {:?}",
        info.errors()
            .iter()
            .map(|error| error.msg())
            .collect::<Vec<_>>()
    );
    let consumer = &info.packages()["consumer"];
    assert_eq!(
        consumer.includes.as_ref().unwrap()[0].get_ref(),
        "prototypes.package_hard"
    );
    assert_eq!(
        consumer.soft_includes.as_ref().unwrap()[0].get_ref(),
        "prototypes.package_soft"
    );
    let deployment = &info.deployments().unwrap()["prod"];
    assert!(
        deployment
            .packages
            .as_ref()
            .unwrap()
            .contains("prototypes.deploy_hard")
    );
    assert!(
        deployment
            .soft_packages
            .as_ref()
            .unwrap()
            .contains("prototypes.deploy_soft")
    );
}

#[test]
fn test_implicit_member_transitive_closure() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-member-transitive-closure.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert_eq!(
        info.errors()
            .iter()
            .map(|error| error.msg())
            .collect::<Vec<_>>(),
        vec![
            "consumer_missing_member must include all nested included packages. Missing prototypes.checkout",
            "missing_member must deploy all nested included packages. Missing prototypes.checkout",
        ]
    );
}

#[test]
fn test_implicit_member_name_must_be_identifier() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-invalid-member-reference.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert_eq!(
        info.errors()
            .iter()
            .map(|error| error.msg())
            .collect::<Vec<_>>(),
        vec![
            "Implicit package member segment bad-name in prototypes.bad-name must be a valid Hack identifier"
        ]
    );
}

#[test]
fn test_implicit_family_and_member_deployment_override() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-deployment-conflict.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert!(info.errors().is_empty());
}

#[test]
fn test_implicit_deployment_template() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-deployment-template.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert!(
        info.errors().is_empty(),
        "unexpected errors: {:?}",
        info.errors().iter().map(|e| e.msg()).collect::<Vec<_>>()
    );
    fn names(set: Option<&NameSet>) -> Vec<&str> {
        set.unwrap()
            .iter()
            .map(|name| name.get_ref().as_str())
            .collect()
    }
    let template = &info.implicit_deployments()["atoms"];
    assert_eq!(
        names(template.packages.as_ref()),
        vec!["intern", "base", "atoms.core"]
    );
    assert_eq!(names(template.soft_packages.as_ref()), vec!["telemetry"]);
}

#[test]
fn test_implicit_deployment_template_requires_family() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-deployment-missing-family.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert_eq!(
        info.errors().iter().map(Error::msg).collect::<Vec<_>>(),
        vec!["implicit_deployments.molecules does not match any implicit_packages family"]
    );
}

#[test]
fn test_deployment_name_must_not_be_an_implicit_family() {
    for fixture in [
        "tests/package-implicit-deployment-name-collision.toml",
        "tests/package-deployment-named-after-family.toml",
    ] {
        let test_path = SRCDIR.as_path().join(fixture);
        let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
        assert_eq!(
            info.errors().iter().map(Error::msg).collect::<Vec<_>>(),
            vec![
                "Deployment atoms has the name of an implicit_packages family; declare it as [implicit_deployments.atoms] instead"
            ],
            "{fixture}"
        );
    }
}

#[test]
fn test_implicit_deployment_template_references_must_be_valid() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-deployment-undefined.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert_eq!(
        info.errors().iter().map(Error::msg).collect::<Vec<_>>(),
        vec![
            "Undefined package: missing_hard",
            "Undefined package: missing_soft",
        ]
    );
}

#[test]
fn test_implicit_deployment_template_closure_includes_the_member() {
    // The closure is checked as if the selected member were deployed, so
    // the template must deploy what the family includes -- `base` behind
    // `intern`, and the soft-included `telemetry`.
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-deployment-incomplete.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert_eq!(
        info.errors().iter().map(Error::msg).collect::<Vec<_>>(),
        vec![
            "implicit_deployments.atoms must deploy all nested included packages. Missing base",
            "implicit_deployments.atoms must soft-deploy all nested soft-included packages. Missing telemetry",
        ]
    );
}

#[test]
fn test_implicit_deployments_disabled() {
    // Templates are gated off with the families they are keyed by.
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-implicit-deployment-template.toml");
    let info = PackageInfo::from_text(false, false, test_path.to_str().unwrap()).unwrap();
    assert!(info.errors().is_empty());
    assert!(info.implicit_packages().is_empty());
    assert!(info.implicit_deployments().is_empty());
}

#[test]
fn test_package_names_must_be_identifiers() {
    let test_path = SRCDIR.as_path().join("tests/package-invalid-names.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    let errors = info
        .errors()
        .iter()
        .map(|error| error.msg())
        .collect::<Vec<_>>();
    assert_eq!(
        errors,
        vec![
            "Package name explicit.bad must be a valid Hack identifier",
            "Implicit package member segment bad-name in prototypes.bad-name must be a valid Hack identifier",
            "Implicit package member segment deploy-bad in prototypes.deploy-bad must be a valid Hack identifier",
            "Implicit package member segment family-bad in prototypes.family-bad must be a valid Hack identifier",
            "Implicit package family name proto.v1 must be a valid Hack identifier",
        ]
    );
}

#[test]
fn test_rollout_transitivity() {
    let test_path = SRCDIR.as_path().join("tests/package-rollout.toml");
    let info = PackageInfo::from_text(false, false, test_path.to_str().unwrap()).unwrap();
    let errors = info.errors.iter().map(|e| e.msg()).collect::<Vec<_>>();
    let expected = [String::from(
        "tmp must include all nested included packages. Missing prod, soft",
    )];
    assert!(errors[0] == expected[0]);
}

#[test]
fn test_loader_paths_must_not_overlap_strict_packages() {
    let test_path = SRCDIR.as_path().join("tests/package-loader-paths.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();

    assert_eq!(
        info.loader_paths(),
        ["loader/", "loose/loader.php", "loose/script", "strictly/"],
        "only well-formed paths outside every strict package survive"
    );
    assert_eq!(
        info.errors().iter().map(Error::msg).collect::<Vec<_>>(),
        vec![
            "strict_isolation.loader_paths entry //strict/nested/ overlaps include_path //strict/ of strict package strict; entries must lie outside every strict package",
            "strict_isolation.loader_paths entry //strict_file.php overlaps include_path //strict_file.php of strict package strict; entries must lie outside every strict package",
            "strict_isolation.loader_paths entry //strict_file.php_extra/ overlaps include_path //strict_file.php of strict package strict; entries must lie outside every strict package",
            "strict_isolation.loader_paths entry //family/member/ overlaps path //family/ of implicit_packages family family; entries must lie outside every strict package",
            "strict_isolation.loader_paths entry // overlaps include_path //strict_file.php of strict package strict; entries must lie outside every strict package",
            "include_path loader-without-slashes/ is malformed: paths must start with // and cannot include ./ or ../, directories must end with /",
        ]
    );
}

#[test]
fn test_loader_paths_strict_validation() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-loader-paths-strict.toml");

    let non_strict = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();
    assert!(
        non_strict.errors().is_empty(),
        "non-strict parsing does not consult the filesystem"
    );

    let strict = PackageInfo::from_text(true, true, test_path.to_str().unwrap()).unwrap();
    assert_eq!(
        strict.loader_paths(),
        [
            "loader-paths/loader/",
            "loader-paths/nested/dir/marker.toml"
        ]
    );
    assert_eq!(
        strict.errors().iter().map(Error::msg).collect::<Vec<_>>(),
        vec![
            "include_path loader-paths/missing/ does not exist",
            "include_path loader-paths/loader is malformed: paths must start with // and cannot include ./ or ../, directories must end with /",
            "package path //loader-paths/nested/dir/marker.toml/ must be a directory",
        ]
    );
}

#[test]
fn test_loader_paths_must_not_nest() {
    let test_path = SRCDIR
        .as_path()
        .join("tests/package-loader-paths-nested.toml");
    let info = PackageInfo::from_text(false, true, test_path.to_str().unwrap()).unwrap();

    assert_eq!(
        info.loader_paths(),
        ["loader/", "loose/script", "loose/script_extra/"],
        "a file entry covers only itself, so it does not contain the directory it prefixes"
    );
    assert_eq!(
        info.errors().iter().map(Error::msg).collect::<Vec<_>>(),
        vec![
            "strict_isolation.loader_paths entry //loader/nested/ is nested under entry //loader/; entries must not be nested",
            "strict_isolation.loader_paths entry //loader/deep/file.php is nested under entry //loader/; entries must not be nested",
        ]
    );
}
