// Copyright 2014-2016 Johannes Köster.
// Licensed under the MIT license (http://opensource.org/licenses/MIT)
// This file may not be copied, modified, or distributed
// except according to those terms.

//! # Rust-bio (trimmed)
//!
//! A trimmed copy of the rust-bio crate that keeps the alphabet utilities and
//! the q-gram index used by our read seeding pipeline.

#[macro_use]
extern crate serde_derive;

pub mod alphabets;
pub mod data_structures;
pub mod utils;
