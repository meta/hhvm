/**
 * Copyright (c) Meta, Inc.
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree. An additional
 * directory.
 *
 */
use cxx::CxxString;

#[cxx::bridge(namespace = "HPHP::package")]
mod ffi {
    #[derive(Default)]
    struct PackageInfo {
        packages: Vec<PackageMapEntry>,
        deployments: Vec<DeploymentMapEntry>,
        implicit_package_families: Vec<ImplicitPackageFamilyMapEntry>,
        /// `[implicit_deployments.<family>]` templates, keyed by family name.
        /// The active deployment and `SelectImplicitPackage` options select
        /// members in addition to the configured template.
        implicit_deployments: Vec<DeploymentMapEntry>,
        package_and_implicit_family_paths_in_lookup_order: Vec<PackageOrImplicitFamilyPath>,
        loader_paths: Vec<String>,
        errors: Vec<String>,
    }
    struct PackageOrImplicitFamilyPath {
        path: String,
        package: PackageMapEntry,
    }
    struct PackageMapEntry {
        name: String,
        package: Package,
    }
    struct Package {
        includes: Vec<String>,
        soft_includes: Vec<String>,
        include_paths: Vec<String>,
        enable_strict_isolation: bool,
        raise_dynamic_class_load_error: bool,
        is_implicit: bool,
        allow_deployed_packages_checking: bool,
    }
    struct DeploymentMapEntry {
        name: String,
        deployment: Deployment,
    }
    struct Deployment {
        packages: Vec<String>,
        soft_packages: Vec<String>,
    }
    struct ImplicitPackageFamilyMapEntry {
        name: String,
        family: ImplicitPackageFamily,
    }
    struct ImplicitPackageFamily {
        path: String,
        includes: Vec<String>,
        soft_includes: Vec<String>,
        raise_dynamic_class_load_error: bool,
    }
    extern "Rust" {
        pub fn package_info(
            packages_toml: &CxxString,
            enable_implicit_packages: bool,
        ) -> PackageInfo;
        pub fn is_valid_package_name_segment(name: &CxxString) -> bool;
    }
}

pub fn is_valid_package_name_segment(name: &CxxString) -> bool {
    name.to_str().is_ok_and(hack_name::is_valid_identifier)
}

pub fn package_info(packages_toml: &CxxString, enable_implicit_packages: bool) -> ffi::PackageInfo {
    // HHVM should not perform validation of include_paths, so invoking from_text_non_strict.
    let s = packages::PackageInfo::from_text_non_strict(
        enable_implicit_packages,
        &packages_toml.to_string(),
    );
    match s {
        Ok(info) => {
            let convert = |v: Option<&packages::NameSet>| {
                v.map(|v| v.iter().map(|v| v.get_ref().clone()).collect())
                    .unwrap_or_default()
            };
            let packages = info
                .packages()
                .iter()
                .map(|(name, package)| {
                    let package_ffi = ffi::Package {
                        includes: convert(package.includes.as_ref()),
                        soft_includes: convert(package.soft_includes.as_ref()),
                        include_paths: convert(package.include_paths.as_ref()),
                        enable_strict_isolation: package.enable_strict_isolation,
                        raise_dynamic_class_load_error: package
                            .should_raise_dynamic_class_load_error(),
                        is_implicit: false,
                        allow_deployed_packages_checking: package.allow_deployed_packages_checking,
                    };
                    ffi::PackageMapEntry {
                        name: name.get_ref().to_string(),
                        package: package_ffi,
                    }
                })
                .collect();
            let deployments = info
                .deployments()
                .map(|deployments_unwrapped| {
                    deployments_unwrapped
                        .iter()
                        .map(|(name, deployment)| {
                            let deployment_ffi = ffi::Deployment {
                                packages: convert(deployment.packages.as_ref()),
                                soft_packages: convert(deployment.soft_packages.as_ref()),
                            };
                            ffi::DeploymentMapEntry {
                                name: name.get_ref().into(),
                                deployment: deployment_ffi,
                            }
                        })
                        .collect()
                })
                .unwrap_or_default();
            let implicit_package_families = info
                .implicit_packages()
                .iter()
                .map(|(name, family)| ffi::ImplicitPackageFamilyMapEntry {
                    name: name.get_ref().into(),
                    family: ffi::ImplicitPackageFamily {
                        path: family.path.get_ref().into(),
                        includes: convert(family.includes.as_ref()),
                        soft_includes: convert(family.soft_includes.as_ref()),
                        raise_dynamic_class_load_error: family
                            .should_raise_dynamic_class_load_error(),
                    },
                })
                .collect();
            let implicit_deployments = info
                .implicit_deployments()
                .iter()
                .map(|(name, template)| ffi::DeploymentMapEntry {
                    name: name.get_ref().into(),
                    deployment: ffi::Deployment {
                        packages: convert(template.packages.as_ref()),
                        soft_packages: convert(template.soft_packages.as_ref()),
                    },
                })
                .collect();
            let package_and_implicit_family_paths_in_lookup_order = info
                .include_path_to_package_map()
                .iter()
                .map(|(path, package)| match package {
                    packages::PackageOrImplicitPackage::Package(name, package) => {
                        ffi::PackageOrImplicitFamilyPath {
                            path: path.clone(),
                            package: ffi::PackageMapEntry {
                                name: name.get_ref().clone(),
                                package: ffi::Package {
                                    includes: convert(package.includes.as_ref()),
                                    soft_includes: convert(package.soft_includes.as_ref()),
                                    include_paths: convert(package.include_paths.as_ref()),
                                    enable_strict_isolation: package.enable_strict_isolation,
                                    raise_dynamic_class_load_error: package
                                        .should_raise_dynamic_class_load_error(),
                                    is_implicit: false,
                                    allow_deployed_packages_checking: package
                                        .allow_deployed_packages_checking,
                                },
                            },
                        }
                    }
                    packages::PackageOrImplicitPackage::ImplicitPackage(name, family) => {
                        ffi::PackageOrImplicitFamilyPath {
                            path: path.clone(),
                            package: ffi::PackageMapEntry {
                                name: name.get_ref().clone(),
                                package: ffi::Package {
                                    includes: convert(family.includes.as_ref()),
                                    soft_includes: convert(family.soft_includes.as_ref()),
                                    include_paths: vec![family.path.get_ref().clone()],
                                    enable_strict_isolation: true,
                                    raise_dynamic_class_load_error: family
                                        .should_raise_dynamic_class_load_error(),
                                    is_implicit: true,
                                    allow_deployed_packages_checking: false,
                                },
                            },
                        }
                    }
                })
                .collect();
            let errors = info.errors().iter().map(|e| e.msg()).collect();
            ffi::PackageInfo {
                packages,
                deployments,
                implicit_package_families,
                implicit_deployments,
                package_and_implicit_family_paths_in_lookup_order,
                loader_paths: info.loader_paths().to_vec(),
                errors,
            }
        }
        Err(_e) => ffi::PackageInfo::default(),
    }
}
