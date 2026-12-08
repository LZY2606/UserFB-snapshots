//! Minimal integer helpers (replaces the `btoi` and `num-traits` crates).

use std::fmt;

pub trait Zero: Sized {
    fn zero() -> Self;
}
pub trait FromPrimitive: Sized {
    fn from_u8(n: u8) -> Option<Self>;
}
pub trait CheckedAdd: Sized {
    fn checked_add(&self, v: &Self) -> Option<Self>;
}
pub trait CheckedSub: Sized {
    fn checked_sub(&self, v: &Self) -> Option<Self>;
}
pub trait CheckedMul: Sized {
    fn checked_mul(&self, v: &Self) -> Option<Self>;
}

macro_rules! impl_int {
    ($($t:ty)*) => {$(
        impl Zero for $t { fn zero() -> Self { 0 } }
        impl FromPrimitive for $t { fn from_u8(n: u8) -> Option<Self> { <$t>::try_from(n).ok() } }
        impl CheckedAdd for $t { fn checked_add(&self, v: &Self) -> Option<Self> { <$t>::checked_add(*self, *v) } }
        impl CheckedSub for $t { fn checked_sub(&self, v: &Self) -> Option<Self> { <$t>::checked_sub(*self, *v) } }
        impl CheckedMul for $t { fn checked_mul(&self, v: &Self) -> Option<Self> { <$t>::checked_mul(*self, *v) } }
    )*};
}
impl_int!(i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize);

#[derive(Debug, Clone, PartialEq, Eq)]
enum ErrorKind {
    Empty,
    InvalidDigit,
    PosOverflow,
    NegOverflow,
}

/// An error that can occur when parsing an integer
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParseIntegerError {
    kind: ErrorKind,
}

impl fmt::Display for ParseIntegerError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self.kind {
            ErrorKind::Empty => "cannot parse integer from empty string",
            ErrorKind::InvalidDigit => "invalid digit found in string",
            ErrorKind::PosOverflow => "number too large to fit in target type",
            ErrorKind::NegOverflow => "number too small to fit in target type",
        })
    }
}

impl std::error::Error for ParseIntegerError {}

/// Parse an optionally signed decimal integer with overflow checks
pub fn btoi<I>(bytes: &[u8]) -> Result<I, ParseIntegerError>
where
    I: FromPrimitive + Zero + CheckedAdd + CheckedSub + CheckedMul,
{
    let err = |kind| ParseIntegerError { kind };
    let (neg, digits) = match bytes.first() {
        None => return Err(err(ErrorKind::Empty)),
        Some(b'-') => (true, &bytes[1..]),
        Some(b'+') => (false, &bytes[1..]),
        Some(_) => (false, bytes),
    };
    if digits.is_empty() {
        return Err(err(ErrorKind::Empty));
    }
    let ten = I::from_u8(10).ok_or(err(ErrorKind::PosOverflow))?;
    let mut result = I::zero();
    for &c in digits {
        let d = match c {
            b'0'..=b'9' => c - b'0',
            _ => return Err(err(ErrorKind::InvalidDigit)),
        };
        let x = I::from_u8(d).ok_or(err(ErrorKind::PosOverflow))?;
        let ovf = if neg { ErrorKind::NegOverflow } else { ErrorKind::PosOverflow };
        result = result.checked_mul(&ten).ok_or(err(ovf.clone()))?;
        result = if neg { result.checked_sub(&x) } else { result.checked_add(&x) }.ok_or(err(ovf))?;
    }
    Ok(result)
}
