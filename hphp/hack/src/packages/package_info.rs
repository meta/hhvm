// Copyright (c) Meta, Inc. and its affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

use std::path::Path;

use anyhow::Context;
use anyhow::Result;
use hack_name::is_valid_identifier;
use toml::Spanned;

use crate::config::*;
use crate::error::*;
use crate::types::DeploymentMap;
use crate::types::ImplicitDeploymentMap;
use crate::types::ImplicitPackage;
use crate::types::ImplicitPackageMap;
pub use crate::types::NameSet;
use crate::types::Package;
use crate::types::PackageMap;

struct PackagePathValidation {
    valid: bool,
    is_directory: Option<bool>,
}

struct PackagePathValidator<'a> {
    packages_toml_dir: &'a Path,
    strict: bool,
}

impl PackagePathValidator<'_> {
    fn validate_and_normalize(
        &self,
        configured_path: &mut Spanned<String>,
        errors: &mut Vec<Error>,
    ) -> PackagePathValidation {
        let original = configured_path.get_ref().clone();
        let span = configured_path.span();
        let relative = original.strip_prefix("//").unwrap_or(&original).to_owned();
        *configured_path.get_mut() = relative.clone();

        let mut valid = true;
        if !original.starts_with("//") || original.contains("./") {
            errors.push(Error::malformed_include_path(
                original.clone(),
                span.clone(),
            ));
            valid = false;
        }

        if !self.strict {
            return PackagePathValidation {
                valid,
                is_directory: None,
            };
        }

        let filesystem_path = relative.trim_end_matches('/');
        let is_directory = match std::fs::metadata(self.packages_toml_dir.join(filesystem_path)) {
            Ok(metadata) => {
                if metadata.is_dir() && !original.ends_with('/') {
                    if valid {
                        errors.push(Error::malformed_include_path(relative, span.clone()));
                    }
                    valid = false;
                }
                Some(metadata.is_dir())
            }
            Err(_) => {
                errors.push(Error::invalid_include_path(relative, span));
                valid = false;
                None
            }
        };
        PackagePathValidation {
            valid,
            is_directory,
        }
    }
}

/// Whether normalized package path `path` covers `other`. A directory, or the
/// empty root, covers everything under it; a file covers only itself.
fn covers(path: &str, other: &str) -> bool {
    if path.is_empty() || path.ends_with('/') {
        other.starts_with(path)
    } else {
        other == path
    }
}

/// Normalizes `[strict_isolation] loader_paths`, dropping invalid and nested entries
/// and any that overlap a strict package, so that no strict package can load another.
fn validate_loader_paths(
    config: &mut Config,
    path_validator: &PackagePathValidator<'_>,
    errors: &mut Vec<Error>,
) -> Vec<String> {
    let Some(loader_paths) = config.strict_isolation.loader_paths.take() else {
        return vec![];
    };
    let strict_paths: Vec<(&str, String)> = config
        .packages
        .iter()
        .filter(|(_, package)| package.enable_strict_isolation)
        .flat_map(|(name, package)| {
            package
                .include_paths
                .iter()
                .flat_map(|paths| paths.iter())
                .map(move |path| {
                    let path = path.get_ref().as_str();
                    let other =
                        format!("include_path //{path} of strict package {}", name.get_ref());
                    (path, other)
                })
        })
        .chain(config.implicit_packages.iter().map(|(name, family)| {
            let path = family.path.get_ref().as_str();
            let other = format!(
                "path //{path} of implicit_packages family {}",
                name.get_ref()
            );
            (path, other)
        }))
        .collect();

    let candidates: Vec<Spanned<String>> = loader_paths
        .iter()
        .filter_map(|loader_path| {
            let mut loader_path = loader_path.clone();
            let validation = path_validator.validate_and_normalize(&mut loader_path, errors);
            if !validation.valid {
                return None;
            }
            let path = loader_path.get_ref().as_str();
            if validation.is_directory == Some(false) && path.ends_with('/') {
                errors.push(Error::package_path_not_directory(
                    path.to_owned(),
                    loader_path.span(),
                ));
                return None;
            }
            // Package membership is a raw prefix match, so a strict file entry
            // also claims the paths it prefixes.
            if let Some((_, other)) = strict_paths
                .iter()
                .find(|(strict_path, _)| path.starts_with(strict_path) || covers(path, strict_path))
            {
                errors.push(Error::loader_path_overlaps_strict_package(
                    &loader_path,
                    other.clone(),
                ));
                return None;
            }
            Some(loader_path)
        })
        .collect();

    candidates
        .iter()
        .filter(|inner| {
            let outer = candidates.iter().find(|outer| {
                outer.get_ref() != inner.get_ref() && covers(outer.get_ref(), inner.get_ref())
            });
            if let Some(outer) = outer {
                errors.push(Error::nested_loader_path(inner, outer.get_ref()));
            }
            outer.is_none()
        })
        .map(|loader_path| loader_path.get_ref().clone())
        .collect()
}

fn validate_implicit_member_paths(config: &Config, packages_toml: &str, errors: &mut Vec<Error>) {
    let packages_toml_path = Path::new(packages_toml).parent().unwrap_or(Path::new("/"));
    let validate_names = |names: &Option<NameSet>, errors: &mut Vec<Error>| {
        for name in names.iter().flat_map(|names| names.iter()) {
            let Some((family_name, member_name)) = split_member_name(name.get_ref()) else {
                continue;
            };
            if !is_valid_identifier(member_name) {
                continue;
            }
            let Some(family) = config
                .implicit_packages
                .iter()
                .find_map(|(name, family)| (name.get_ref() == family_name).then_some(family))
            else {
                continue;
            };
            let member_path = format!("{}{}/", family.path.get_ref(), member_name);
            if !packages_toml_path.join(&member_path).is_dir() {
                errors.push(Error::implicit_member_does_not_exist(name, member_path));
            }
        }
    };

    for package in config.packages.values() {
        validate_names(&package.includes, errors);
        validate_names(&package.soft_includes, errors);
    }
    if let Some(deployments) = &config.deployments {
        for deployment in deployments.values() {
            validate_names(&deployment.packages, errors);
            validate_names(&deployment.soft_packages, errors);
        }
    }
    for family in config.implicit_packages.values() {
        validate_names(&family.includes, errors);
        validate_names(&family.soft_includes, errors);
    }
    for template in config.implicit_deployments.values() {
        validate_names(&template.packages, errors);
        validate_names(&template.soft_packages, errors);
    }
}

/// A declaration referenced by the ordered package path map.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PackageOrImplicitPackage {
    Package(Spanned<String>, Package),
    ImplicitPackage(Spanned<String>, ImplicitPackage),
}

#[derive(Debug, Default)]
pub struct PackageInfo {
    packages: PackageMap,
    deployments: Option<DeploymentMap>,
    implicit_packages: ImplicitPackageMap,
    implicit_deployments: ImplicitDeploymentMap,
    include_path_to_package_map: Vec<(String, PackageOrImplicitPackage)>,
    loader_paths: Vec<String>,
    line_offsets: Vec<usize>,
    errors: Vec<Error>,
}

impl PackageInfo {
    fn from_text(
        strict: bool,
        enable_implicit_packages: bool,
        packages_toml: &str,
    ) -> Result<PackageInfo> {
        let mut errors = vec![];

        // read the PACKAGES.toml file
        let contents = std::fs::read_to_string(packages_toml)
            .with_context(|| format!("Failed to read config file with path: {}", packages_toml))?;
        let mut config: Config = toml::from_str(&contents)
            .with_context(|| format!("Failed to parse config file with contents: {}", contents))?;
        let line_offsets = contents
            .char_indices()
            .filter(|&(_i, c)| c == '\n')
            .map(|(i, _)| i)
            .collect::<Vec<_>>();
        let path_validator = PackagePathValidator {
            packages_toml_dir: Path::new(packages_toml).parent().unwrap_or(Path::new("/")),
            strict,
        };

        // perform error check on include_paths
        for (_, package) in config.packages.iter_mut() {
            if let Some(dirs) = &mut package.include_paths {
                let dirs_cloned = dirs.clone();
                dirs_cloned.iter().for_each(|d| {
                    let mut spanned_dir = dirs.take(d).unwrap();
                    path_validator.validate_and_normalize(&mut spanned_dir, &mut errors);
                    dirs.insert(spanned_dir);
                });
                dirs.sort_by(|a, b| b.get_ref().cmp(a.get_ref()));
            }
        }

        if !enable_implicit_packages {
            // Keep the feature inert when gated off: ignore family declarations
            // and the deployment templates keyed by them before validating or
            // transporting package configuration.
            config.implicit_packages.clear();
            config.implicit_deployments.clear();
        } else {
            // Normalize family paths like include_paths. A family path is always
            // directory-shaped, and strict parsing also validates it against the
            // filesystem through the same helper used for include_paths.
            let mut invalid: Vec<Spanned<String>> = vec![];
            for (name, fam) in config.implicit_packages.iter_mut() {
                let original = fam.path.get_ref().clone();
                let span = fam.path.span();
                let mut validation =
                    path_validator.validate_and_normalize(&mut fam.path, &mut errors);
                if validation.valid && !original.ends_with('/') {
                    errors.push(Error::malformed_include_path(original, span.clone()));
                    validation.valid = false;
                } else if validation.valid && validation.is_directory == Some(false) {
                    errors.push(Error::package_path_not_directory(
                        fam.path.get_ref().clone(),
                        span,
                    ));
                    validation.valid = false;
                }
                if !validation.valid {
                    invalid.push(name.clone());
                }
            }
            for name in invalid {
                config.implicit_packages.shift_remove(&name);
            }
        }

        if strict {
            validate_implicit_member_paths(&config, packages_toml, &mut errors);
        }
        let loader_paths = validate_loader_paths(&mut config, &path_validator, &mut errors);
        config.check_config(&mut errors);

        // Sort paths in reverse lexicographic order so the first prefix match
        // is the most specific package path.
        let mut include_path_to_package_map = config
            .packages
            .iter()
            .flat_map(|(name, package)| {
                package
                    .include_paths
                    .as_ref()
                    .into_iter()
                    .flat_map(|paths| paths.iter())
                    .map(|path| {
                        (
                            path.get_ref().clone(),
                            PackageOrImplicitPackage::Package(name.clone(), package.clone()),
                        )
                    })
            })
            .chain(config.implicit_packages.iter().map(|(name, family)| {
                (
                    family.path.get_ref().clone(),
                    PackageOrImplicitPackage::ImplicitPackage(name.clone(), family.clone()),
                )
            }))
            .collect::<Vec<_>>();
        include_path_to_package_map.sort_by(|(left, _), (right, _)| right.cmp(left));

        Ok(Self {
            packages: config.packages,
            deployments: config.deployments,
            implicit_packages: config.implicit_packages,
            implicit_deployments: config.implicit_deployments,
            include_path_to_package_map,
            loader_paths,
            line_offsets,
            errors,
        })
    }

    pub fn from_text_strict(
        enable_implicit_packages: bool,
        packages_toml: &str,
    ) -> Result<PackageInfo> {
        PackageInfo::from_text(true, enable_implicit_packages, packages_toml)
    }

    pub fn from_text_non_strict(
        enable_implicit_packages: bool,
        packages_toml: &str,
    ) -> Result<PackageInfo> {
        PackageInfo::from_text(false, enable_implicit_packages, packages_toml)
    }

    pub fn packages(&self) -> &PackageMap {
        &self.packages
    }

    pub fn deployments(&self) -> Option<&DeploymentMap> {
        self.deployments.as_ref()
    }

    pub fn implicit_packages(&self) -> &ImplicitPackageMap {
        &self.implicit_packages
    }

    /// The `[implicit_deployments]` templates, keyed by family name.
    pub fn implicit_deployments(&self) -> &ImplicitDeploymentMap {
        &self.implicit_deployments
    }

    /// Returns package paths in reverse lexicographic order so prefix lookup
    /// selects the most specific configured path first.
    pub fn include_path_to_package_map(&self) -> &[(String, PackageOrImplicitPackage)] {
        &self.include_path_to_package_map
    }

    /// Normalized `[strict_isolation] loader_paths` that passed validation.
    pub fn loader_paths(&self) -> &[String] {
        &self.loader_paths
    }

    pub fn errors(&self) -> &[Error] {
        &self.errors[..]
    }

    pub fn line_number(&self, byte_offset: usize) -> usize {
        match self.line_offsets.binary_search(&byte_offset) {
            Ok(n) | Err(n) => n + 1,
        }
    }

    pub fn beginning_of_line(&self, line_number: usize) -> usize {
        if line_number == 1 {
            1
        } else {
            let line_idx = line_number - 1;
            let prev_line_idx = line_idx - 1;
            let prev_line_end = self.line_offsets[prev_line_idx];
            prev_line_end + 1
        }
    }
}

#[cfg(test)]
#[path = "package_info_test.rs"]
mod test;
