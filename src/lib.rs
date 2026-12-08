#![warn(clippy::all)]
#![allow(clippy::large_enum_variant)]
#![allow(clippy::module_inception)]
#![allow(clippy::type_complexity)]

//! Storage layer extracted from toyDB: the BitCask log-structured key/value
//! engine, the MVCC transaction layer on top of it, and the encodings they use.

pub mod encoding;
pub mod error;
pub mod storage;
