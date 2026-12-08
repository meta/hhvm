// Copyright (c) Meta Platforms, Inc. and affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

use std::marker::PhantomData;
use std::sync::Arc;

use file_provider::FileProvider;
use names::FileSummary;
pub use oxidized::decl_parser_options::DeclParserOptions;
use oxidized::direct_decl_parser::ParsedFileWithHashes;
use pos::RelativePath;
use ty::decl::shallow::NamedDecl;
use ty::decl::shallow::NamedDeclWithHash;
use ty::reason::Reason;

#[derive(Debug, Clone)]
pub struct DeclParser<R: Reason> {
    file_provider: Arc<dyn FileProvider>,
    decl_parser_opts: DeclParserOptions,
    // We could make our parse methods generic over `R` instead, but it's
    // usually more convenient for callers (especially tests) to pin the decl
    // parser to a single Reason type.
    _phantom: PhantomData<R>,
}

impl<R: Reason> DeclParser<R> {
    pub fn new(file_provider: Arc<dyn FileProvider>, decl_parser_opts: DeclParserOptions) -> Self {
        Self {
            file_provider,
            decl_parser_opts,
            _phantom: PhantomData,
        }
    }

    pub fn parse(&self, path: RelativePath) -> anyhow::Result<Vec<NamedDeclWithHash<R>>> {
        let text = self.file_provider.get(path)?;
        self.parse_with_text(path, &text)
    }

    pub fn parse_with_text(
        &self,
        path: RelativePath,
        text: &[u8],
    ) -> anyhow::Result<Vec<NamedDeclWithHash<R>>> {
        let hashed_file = self.parse_impl(path, text);
        let with_hash = |(name, decl, hash)| NamedDeclWithHash {
            decl: NamedDecl::from((name, decl)),
            hash,
        };
        Ok(hashed_file.into_iter().map(with_hash).collect())
    }
    pub fn parse_and_summarize(
        &self,
        path: RelativePath,
    ) -> anyhow::Result<(Vec<NamedDeclWithHash<R>>, FileSummary)> {
        let text = self.file_provider.get(path)?;
        let hashed_file = self.parse_impl(path, &text);
        let summary = names::FileSummary::new(&hashed_file);
        let with_hash = |(name, decl, hash)| NamedDeclWithHash {
            decl: NamedDecl::from((name, decl)),
            hash,
        };
        let decls = hashed_file.into_iter().map(with_hash).collect();
        Ok((decls, summary))
    }

    /// Parse and hash decls, removing stdlib decls if that's what parser-options say.
    pub fn parse_impl(&self, path: RelativePath, text: &[u8]) -> ParsedFileWithHashes {
        let prefix = path.prefix();
        let opts = &self.decl_parser_opts;
        let deregister_php_stdlib_if_hhi = opts.deregister_php_stdlib;
        let parsed_file = direct_decl_parser::parse_decls_for_typechecking(opts, path.into(), text);
        ParsedFileWithHashes::new(parsed_file, deregister_php_stdlib_if_hhi, prefix)
    }
}
