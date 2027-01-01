//! Deterministic simulation core: world, entities, fixed-step loop.
//! No I/O, no networking, no wall-clock.

pub mod hash;
mod rules;
mod sim;
mod world;

pub use hash::{Fnv1a64, canonical_f32_bits};
pub use rules::{
    FieldReader, FieldWriter, GameRules, JoinData, MapData, PlayerId, Resources, Schema, StepCtx,
    Wire,
};
pub use sim::Sim;
pub use world::{Entity, EntityId, Replication, World};
