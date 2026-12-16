//! Minimal subset of crossbeam-utils for CachePadded and Backoff.

#![no_std]

#[cfg(feature = "std")]
extern crate std;

mod primitive {
    pub(crate) mod hint {
        pub(crate) use core::hint::spin_loop;
    }
}

mod backoff;
pub use crate::backoff::Backoff;

mod cache_padded;
pub use crate::cache_padded::CachePadded;
