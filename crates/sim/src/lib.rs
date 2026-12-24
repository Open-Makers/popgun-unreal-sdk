//! Deterministic simulation core: world, entities, fixed-step loop.
//! No I/O, no networking, no wall-clock.

mod rules;
mod sim;
mod world;

pub use rules::{
    FieldReader, FieldWriter, GameRules, JoinData, MapData, PlayerId, Resources, Schema, StepCtx,
    Wire,
};
pub use sim::Sim;
pub use world::{Entity, EntityId, Replication, World};
