use std::any::{Any, TypeId};
use std::collections::{BTreeMap, HashMap};

use rand_pcg::Pcg64;

use crate::{EntityId, World};

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct PlayerId(pub u32);

/// Marker for types that can be put on the wire; encoding lives in `protocol`.
pub trait Wire {}

/// Marker for config types that describe their own schema (editor/tuning UI).
pub trait Schema {}

#[derive(Clone, Debug, Default)]
pub struct MapData {
    pub name: String,
}

#[derive(Clone, Debug, Default)]
pub struct JoinData {
    pub name: String,
}

/// Minimal little-endian byte writer for entity fields.
#[derive(Default)]
pub struct FieldWriter {
    bytes: Vec<u8>,
}

impl FieldWriter {
    pub fn write_u8(&mut self, v: u8) {
        self.bytes.push(v);
    }

    pub fn write_u32(&mut self, v: u32) {
        self.bytes.extend_from_slice(&v.to_le_bytes());
    }

    pub fn write_f32(&mut self, v: f32) {
        self.bytes.extend_from_slice(&v.to_le_bytes());
    }

    pub fn as_bytes(&self) -> &[u8] {
        &self.bytes
    }
}

/// Minimal little-endian byte reader matching [`FieldWriter`]; never panics on truncated input.
pub struct FieldReader<'a> {
    bytes: &'a [u8],
}

impl<'a> FieldReader<'a> {
    pub fn new(bytes: &'a [u8]) -> Self {
        Self { bytes }
    }

    pub fn read_u8(&mut self) -> Option<u8> {
        let (&first, rest) = self.bytes.split_first()?;
        self.bytes = rest;
        Some(first)
    }

    pub fn read_u32(&mut self) -> Option<u32> {
        let (head, rest) = self.bytes.split_at_checked(4)?;
        self.bytes = rest;
        Some(u32::from_le_bytes(head.try_into().ok()?))
    }

    pub fn read_f32(&mut self) -> Option<f32> {
        let (head, rest) = self.bytes.split_at_checked(4)?;
        self.bytes = rest;
        Some(f32::from_le_bytes(head.try_into().ok()?))
    }

    pub fn remaining(&self) -> usize {
        self.bytes.len()
    }

    pub fn is_empty(&self) -> bool {
        self.bytes.is_empty()
    }
}

/// Per-tick deterministic resource bag keyed by `TypeId`.
/// Lookup-only (no iteration API) so `TypeId` hash order can never affect simulation determinism.
#[derive(Default)]
pub struct Resources {
    map: HashMap<TypeId, Box<dyn Any + Send>>,
}

impl Resources {
    pub fn insert<T: Send + 'static>(&mut self, value: T) -> Option<T> {
        self.map
            .insert(TypeId::of::<T>(), Box::new(value))
            .and_then(|prev| prev.downcast::<T>().ok().map(|b| *b))
    }

    pub fn get<T: Send + 'static>(&self) -> Option<&T> {
        self.map
            .get(&TypeId::of::<T>())
            .and_then(|b| b.downcast_ref::<T>())
    }

    pub fn get_mut<T: Send + 'static>(&mut self) -> Option<&mut T> {
        self.map
            .get_mut(&TypeId::of::<T>())
            .and_then(|b| b.downcast_mut::<T>())
    }

    pub fn contains<T: Send + 'static>(&self) -> bool {
        self.map.contains_key(&TypeId::of::<T>())
    }
}

/// Everything a rules `step` may touch for one tick.
pub struct StepCtx<'a, R: GameRules + ?Sized> {
    pub tick: u64,
    pub dt: f32,
    pub world: &'a mut World,
    pub inputs: &'a BTreeMap<PlayerId, R::Input>,
    pub rng: &'a mut Pcg64,
    pub events: &'a mut Vec<R::Event>,
    pub resources: &'a mut Resources,
}

impl<R: GameRules + ?Sized> StepCtx<'_, R> {
    pub fn emit(&mut self, event: R::Event) {
        self.events.push(event);
    }
}

pub trait GameRules: 'static {
    const VERSION: u16 = 1;
    /// Module names that must be enabled in the instance manifest for this ruleset.
    const REQUIRES: &'static [&'static str] = &[];

    type Input: Wire + Default + Clone;
    type Event: Wire;
    type Config: Schema;
    type State;

    fn init(map: &MapData, cfg: &Self::Config, world: &mut World) -> Self::State;
    /// Clamp or neutralise disallowed input at the trust boundary.
    fn sanitize(input: &mut Self::Input, cfg: &Self::Config);
    fn on_join(st: &mut Self::State, world: &mut World, p: PlayerId, data: &JoinData);
    fn on_leave(st: &mut Self::State, world: &mut World, p: PlayerId);
    /// Called when a previously disconnected player resumes their session within the reconnect window.
    fn on_reconnect(_st: &mut Self::State, _p: PlayerId) {}
    fn step(st: &mut Self::State, ctx: &mut StepCtx<'_, Self>, cfg: &Self::Config);
    /// Which fields of an entity to send; the core handles deltas, priorities and budget.
    fn write_entity(st: &Self::State, world: &World, e: EntityId, w: &mut FieldWriter);
    /// Optional per-player reliable payloads (e.g. chunk snapshots, world deltas).
    fn drain_client_payloads(_st: &mut Self::State, _p: PlayerId) -> Vec<Vec<u8>> {
        Vec::new()
    }
    /// Optional binary world snapshot for periodic off-tick autosave and graceful shutdown.
    fn snapshot_state(_st: &Self::State, _world: &World) -> Option<Vec<u8>> {
        None
    }
    /// Restores rules state from bytes previously returned by `snapshot_state`.
    fn restore_state(_st: &mut Self::State, _bytes: &[u8]) -> Result<(), String> {
        Ok(())
    }
}
