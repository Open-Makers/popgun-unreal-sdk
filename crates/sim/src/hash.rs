//! Deterministic 64-bit FNV-1a streaming hasher and canonical float encoding.
//!
//! Shared across genre crates for map/content hashes. Canonical float encoding
//! collapses `-0.0` to `+0.0` and all NaN payloads to a single quiet NaN so
//! semantically identical floats always produce the same hash across platforms.

const OFFSET_BASIS: u64 = 0xcbf2_9ce4_8422_2325;
const PRIME: u64 = 0x0000_0100_0000_01b3;
const CANONICAL_NAN_BITS: u32 = 0x7fc0_0000;

/// Canonical IEEE-754 bit pattern for `f32`: `-0.0` maps to `+0.0` bits (`0`),
/// and every NaN maps to `0x7fc0_0000`.
#[must_use]
pub const fn canonical_f32_bits(v: f32) -> u32 {
    if v.is_nan() {
        CANONICAL_NAN_BITS
    } else if v == 0.0 {
        0.0_f32.to_bits()
    } else {
        v.to_bits()
    }
}

/// Streaming 64-bit FNV-1a hasher using little-endian multi-byte encoding.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Fnv1a64 {
    state: u64,
}

impl Fnv1a64 {
    #[must_use]
    pub const fn new() -> Self {
        Self {
            state: OFFSET_BASIS,
        }
    }

    pub fn write_u8(&mut self, v: u8) {
        self.state ^= u64::from(v);
        self.state = self.state.wrapping_mul(PRIME);
    }

    pub fn write_u32(&mut self, v: u32) {
        self.write_bytes(&v.to_le_bytes());
    }

    pub fn write_u64(&mut self, v: u64) {
        self.write_bytes(&v.to_le_bytes());
    }

    pub fn write_f32(&mut self, v: f32) {
        self.write_u32(canonical_f32_bits(v));
    }

    pub fn write_bytes(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.write_u8(b);
        }
    }

    #[must_use]
    pub const fn finish(&self) -> u64 {
        self.state
    }
}

impl Default for Fnv1a64 {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn empty_hash_is_offset_basis() {
        assert_eq!(Fnv1a64::new().finish(), OFFSET_BASIS);
    }

    #[test]
    fn known_vector_matches_fnv1a64() {
        let mut h = Fnv1a64::new();
        h.write_bytes(b"popgun-space/carriers/v7");
        assert_eq!(h.finish(), 0xcbdf_14d9_48f4_d797);
    }

    #[test]
    fn canonical_f32_bits_normalizes_zero_and_nans() {
        assert_eq!(canonical_f32_bits(0.0), 0);
        assert_eq!(canonical_f32_bits(-0.0), 0);
        assert_eq!(canonical_f32_bits(f32::NAN), 0x7fc0_0000);
        assert_eq!(canonical_f32_bits(-f32::NAN), 0x7fc0_0000);
        assert_eq!(canonical_f32_bits(f32::from_bits(0x7fc0_1234)), 0x7fc0_0000);
        assert_eq!(canonical_f32_bits(f32::from_bits(0x7f80_0001)), 0x7fc0_0000);
        assert_eq!(canonical_f32_bits(1.5), 1.5_f32.to_bits());
        assert_eq!(canonical_f32_bits(-1.5), (-1.5_f32).to_bits());
    }

    #[test]
    fn write_f32_treats_signed_zeros_equally() {
        let mut a = Fnv1a64::new();
        a.write_f32(0.0);
        let mut b = Fnv1a64::new();
        b.write_f32(-0.0);
        assert_eq!(a.finish(), b.finish());
    }
}
