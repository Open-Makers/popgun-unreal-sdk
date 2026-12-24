use glam::{Quat, Vec3};
use slotmap::{SlotMap, new_key_type};

use crate::PlayerId;

new_key_type! {
    /// Generational id: a stale id never resolves to a reused slot.
    pub struct EntityId;
}

/// Bit set telling the replication layer how to treat an entity.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Replication(pub u8);

impl Replication {
    pub const REPLICATED: Self = Self(1);

    pub fn contains(self, other: Self) -> bool {
        self.0 & other.0 == other.0
    }
}

/// Data common to every genre; genre-specific components live in the rules' `State`.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Entity {
    pub position: Vec3,
    pub rotation: Quat,
    pub velocity: Vec3,
    pub owner: Option<PlayerId>,
    pub replication: Replication,
}

#[derive(Default)]
pub struct World {
    entities: SlotMap<EntityId, Entity>,
}

impl World {
    pub fn spawn(&mut self, entity: Entity) -> EntityId {
        self.entities.insert(entity)
    }

    pub fn despawn(&mut self, id: EntityId) -> Option<Entity> {
        self.entities.remove(id)
    }

    pub fn get(&self, id: EntityId) -> Option<&Entity> {
        self.entities.get(id)
    }

    pub fn get_mut(&mut self, id: EntityId) -> Option<&mut Entity> {
        self.entities.get_mut(id)
    }

    pub fn len(&self) -> usize {
        self.entities.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entities.is_empty()
    }

    /// Iterates in slot order, which is deterministic for a given spawn/despawn history.
    pub fn iter(&self) -> impl Iterator<Item = (EntityId, &Entity)> {
        self.entities.iter()
    }

    pub fn iter_mut(&mut self) -> impl Iterator<Item = (EntityId, &mut Entity)> {
        self.entities.iter_mut()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spawn_and_despawn_roundtrip() {
        let mut world = World::default();
        let id = world.spawn(Entity::default());
        assert_eq!(world.len(), 1);
        assert!(world.get(id).is_some());
        assert!(world.despawn(id).is_some());
        assert!(world.is_empty());
    }

    #[test]
    fn stale_id_is_rejected_after_slot_reuse() {
        let mut world = World::default();
        let old = world.spawn(Entity::default());
        world.despawn(old);
        let new = world.spawn(Entity {
            velocity: Vec3::X,
            ..Entity::default()
        });

        assert_ne!(old, new);
        assert!(world.get(old).is_none());
        assert!(world.get_mut(old).is_none());
        assert!(world.despawn(old).is_none());
        assert_eq!(world.get(new).map(|e| e.velocity), Some(Vec3::X));
    }
}
