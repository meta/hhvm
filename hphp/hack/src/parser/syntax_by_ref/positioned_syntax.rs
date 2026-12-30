// Copyright (c) 2019, Facebook, Inc.
// All rights reserved.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

use super::positioned_token::PositionedToken;
use super::positioned_value::PositionedValue;
use super::syntax::Syntax;
use super::syntax_variant_generated::SyntaxVariant;
use crate::lexable_token::LexableToken;
use crate::source_text::SourceText;
use crate::syntax_trait::SyntaxTrait;
use crate::token_kind::TokenKind;

pub type PositionedSyntax<'a> = Syntax<'a, PositionedToken<'a>, PositionedValue<'a>>;

impl PositionedSyntax<'_> {
    // The magnitude of i64::MIN cannot be represented as a positive integer.
    pub fn is_int64_min_literal(&self, source: &SourceText<'_>) -> bool {
        matches!(&self.children, SyntaxVariant::PrefixUnaryExpression(unary)
            if unary.operator.get_token().is_some_and(|t| t.kind() == TokenKind::Minus)
            && matches!(&unary.operand.children, SyntaxVariant::LiteralExpression(literal)
                if literal.expression.text(source) == "9223372036854775808"))
    }
}

impl<'a> SyntaxTrait for Syntax<'a, PositionedToken<'a>, PositionedValue<'a>> {
    fn offset(&self) -> Option<usize> {
        Some(self.start_offset())
    }

    fn width(&self) -> usize {
        self.value.width()
    }

    fn leading_width(&self) -> usize {
        self.value.leading_width()
    }

    fn trailing_width(&self) -> usize {
        self.value.trailing_width()
    }

    fn full_width(&self) -> usize {
        self.leading_width() + self.width() + self.trailing_width()
    }

    fn leading_start_offset(&self) -> usize {
        self.value.start_offset()
    }

    fn extract_text<'src>(&self, source_text: &'src SourceText<'_>) -> Option<&'src str> {
        Some(self.text(source_text))
    }
}
