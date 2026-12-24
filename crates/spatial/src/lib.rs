//! Deterministic 3D spatial grid and spatial bubble partitioning.
//!
//! Uses `BTreeMap` / `BTreeSet` everywhere so iteration order is identical
//! across server and replayer builds.

use std::collections::{BTreeMap, BTreeSet};

use glam::Vec3;

/// Integer cell coordinate in the uniform 3D spatial hash grid.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct CellCoord {
    pub x: i32,
    pub y: i32,
    pub z: i32,
}

/// Identifier of a spatial bubble (one simulated neighborhood of cells).
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct BubbleId(pub u32);

/// Uniform 3D spatial index for deterministic radius queries.
pub struct SpatialGrid {
    cell_size: f32,
    cells: BTreeMap<CellCoord, BTreeSet<u64>>,
    positions: BTreeMap<u64, (CellCoord, Vec3)>,
}

impl SpatialGrid {
    /// Creates a grid with the given positive cell size (clamped to >= 1.0).
    pub fn new(cell_size: f32) -> Self {
        Self {
            cell_size: cell_size.max(1.0),
            cells: BTreeMap::new(),
            positions: BTreeMap::new(),
        }
    }

    pub fn cell_of(&self, pos: Vec3) -> CellCoord {
        CellCoord {
            x: (pos.x / self.cell_size).floor() as i32,
            y: (pos.y / self.cell_size).floor() as i32,
            z: (pos.z / self.cell_size).floor() as i32,
        }
    }

    pub fn upsert(&mut self, entity: u64, pos: Vec3) {
        let next_cell = self.cell_of(pos);
        if let Some((prev_cell, _)) = self.positions.insert(entity, (next_cell, pos)) {
            if prev_cell == next_cell {
                return;
            }
            if let Some(bucket) = self.cells.get_mut(&prev_cell) {
                bucket.remove(&entity);
                if bucket.is_empty() {
                    self.cells.remove(&prev_cell);
                }
            }
        }
        self.cells.entry(next_cell).or_default().insert(entity);
    }

    pub fn remove(&mut self, entity: u64) {
        if let Some((cell, _)) = self.positions.remove(&entity)
            && let Some(bucket) = self.cells.get_mut(&cell)
        {
            bucket.remove(&entity);
            if bucket.is_empty() {
                self.cells.remove(&cell);
            }
        }
    }

    pub fn len(&self) -> usize {
        self.positions.len()
    }

    pub fn is_empty(&self) -> bool {
        self.positions.is_empty()
    }

    /// Returns all entity IDs within `radius` of `center`, sorted deterministically.
    pub fn query_radius(&self, center: Vec3, radius: f32) -> Vec<u64> {
        let r = radius.max(0.0);
        let r_sq = r * r;
        let min = self.cell_of(center - Vec3::splat(r));
        let max = self.cell_of(center + Vec3::splat(r));
        let mut out = BTreeSet::new();
        for x in min.x..=max.x {
            for y in min.y..=max.y {
                for z in min.z..=max.z {
                    let Some(bucket) = self.cells.get(&CellCoord { x, y, z }) else {
                        continue;
                    };
                    for &entity in bucket {
                        if let Some(&(_, pos)) = self.positions.get(&entity)
                            && pos.distance_squared(center) <= r_sq
                        {
                            out.insert(entity);
                        }
                    }
                }
            }
        }
        out.into_iter().collect()
    }

    /// Partitions active entities into bounded spatial bubbles by grouping
    /// occupied cells in deterministic Morton-like coordinate order.
    pub fn partition_bubbles(&self, max_entities_per_bubble: usize) -> Vec<Bubble> {
        let cap = max_entities_per_bubble.max(1);
        let mut bubbles = Vec::new();
        let mut current = Bubble::new(BubbleId(1));

        for (&cell, entities) in &self.cells {
            if !current.entities.is_empty() && current.entities.len() + entities.len() > cap {
                let next_id = BubbleId(bubbles.len() as u32 + 2);
                bubbles.push(current);
                current = Bubble::new(next_id);
            }
            current.cells.push(cell);
            current.entities.extend(entities.iter().copied());
        }
        if !current.entities.is_empty() {
            bubbles.push(current);
        }
        bubbles
    }
}

/// One spatial bubble containing a bounded set of cells and entities.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bubble {
    pub id: BubbleId,
    pub cells: Vec<CellCoord>,
    pub entities: Vec<u64>,
}

impl Bubble {
    fn new(id: BubbleId) -> Self {
        Self {
            id,
            cells: Vec::new(),
            entities: Vec::new(),
        }
    }
}

/// Inclusive 3D cell bounds owned by a dynamic bubble.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BubbleBounds {
    pub min: CellCoord,
    pub max: CellCoord,
}

impl BubbleBounds {
    pub const ALL: Self = Self {
        min: CellCoord {
            x: i32::MIN,
            y: i32::MIN,
            z: i32::MIN,
        },
        max: CellCoord {
            x: i32::MAX,
            y: i32::MAX,
            z: i32::MAX,
        },
    };

    pub fn contains(&self, c: CellCoord) -> bool {
        c.x >= self.min.x
            && c.x <= self.max.x
            && c.y >= self.min.y
            && c.y <= self.max.y
            && c.z >= self.min.z
            && c.z <= self.max.z
    }

    /// Returns the union bounds if `self` and `other` share an exact face along one axis.
    pub fn try_merge_adjacent(&self, other: &Self) -> Option<Self> {
        let same_yz = self.min.y == other.min.y
            && self.max.y == other.max.y
            && self.min.z == other.min.z
            && self.max.z == other.max.z;
        if same_yz {
            if self.max.x < i32::MAX && self.max.x + 1 == other.min.x {
                return Some(Self {
                    min: self.min,
                    max: other.max,
                });
            }
            if other.max.x < i32::MAX && other.max.x + 1 == self.min.x {
                return Some(Self {
                    min: other.min,
                    max: self.max,
                });
            }
        }
        let same_xz = self.min.x == other.min.x
            && self.max.x == other.max.x
            && self.min.z == other.min.z
            && self.max.z == other.max.z;
        if same_xz {
            if self.max.y < i32::MAX && self.max.y + 1 == other.min.y {
                return Some(Self {
                    min: self.min,
                    max: other.max,
                });
            }
            if other.max.y < i32::MAX && other.max.y + 1 == self.min.y {
                return Some(Self {
                    min: other.min,
                    max: self.max,
                });
            }
        }
        let same_xy = self.min.x == other.min.x
            && self.max.x == other.max.x
            && self.min.y == other.min.y
            && self.max.y == other.max.y;
        if same_xy {
            if self.max.z < i32::MAX && self.max.z + 1 == other.min.z {
                return Some(Self {
                    min: self.min,
                    max: other.max,
                });
            }
            if other.max.z < i32::MAX && other.max.z + 1 == self.min.z {
                return Some(Self {
                    min: other.min,
                    max: self.max,
                });
            }
        }
        None
    }
}

/// Hysteresis policy controlling dynamic bubble split and merge decisions.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct BubblePolicy {
    /// Split when a bubble exceeds this many entities.
    pub split_entity_threshold: usize,
    /// Merge two adjacent bubbles when combined entities are at or below this threshold.
    pub merge_entity_threshold: usize,
    /// Split when a bubble's attributed tick-budget load ratio exceeds this value.
    pub split_tick_budget_ratio: f32,
    /// Allow merging when combined attributed load ratio is at or below this value.
    pub merge_tick_budget_ratio: f32,
    /// Minimum ticks between structural changes on the same bubble (prevents oscillation).
    pub cooldown_ticks: u64,
    /// Hard cap on total bubbles.
    pub max_bubbles: usize,
}

impl BubblePolicy {
    /// Creates a validated policy, enforcing strict hysteresis gaps (`merge < split`).
    pub fn validated(mut self) -> Self {
        self.split_entity_threshold = self.split_entity_threshold.max(2);
        self.merge_entity_threshold = self
            .merge_entity_threshold
            .min(self.split_entity_threshold - 1);
        self.split_tick_budget_ratio = self.split_tick_budget_ratio.clamp(0.1, 1.0);
        self.merge_tick_budget_ratio = self
            .merge_tick_budget_ratio
            .clamp(0.0, (self.split_tick_budget_ratio - 0.05).max(0.0));
        self.max_bubbles = self.max_bubbles.max(1);
        self
    }
}

impl Default for BubblePolicy {
    fn default() -> Self {
        Self {
            split_entity_threshold: 64,
            merge_entity_threshold: 24,
            split_tick_budget_ratio: 0.45,
            merge_tick_budget_ratio: 0.20,
            cooldown_ticks: 20,
            max_bubbles: 32,
        }
    }
}

/// Ownership transfer emitted when an entity moves to a different bubble.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct EntityHandoff {
    pub entity_id: u64,
    pub from_bubble: BubbleId,
    pub to_bubble: BubbleId,
}

/// Outcome of one deterministic rebalance pass.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RebalanceReport {
    pub bubbles: Vec<Bubble>,
    pub splits: usize,
    pub merges: usize,
    pub handoffs: Vec<EntityHandoff>,
}

#[derive(Clone, Debug)]
struct BubbleRegion {
    bounds: BubbleBounds,
    last_changed_tick: u64,
}

/// Stateful, deterministic dynamic bubble partitioner with hysteresis.
///
/// Space is partitioned into disjoint axis-aligned cell regions covering all of `i32^3`,
/// so bubble IDs remain stable across ticks and handoffs are emitted only when an
/// entity's owning bubble actually changes.
#[derive(Clone, Debug)]
pub struct BubblePartitioner {
    policy: BubblePolicy,
    next_id: u32,
    regions: BTreeMap<BubbleId, BubbleRegion>,
    entity_owners: BTreeMap<u64, BubbleId>,
}

impl BubblePartitioner {
    pub fn new(policy: BubblePolicy) -> Self {
        let mut regions = BTreeMap::new();
        regions.insert(
            BubbleId(1),
            BubbleRegion {
                bounds: BubbleBounds::ALL,
                last_changed_tick: 0,
            },
        );
        Self {
            policy: policy.validated(),
            next_id: 2,
            regions,
            entity_owners: BTreeMap::new(),
        }
    }

    pub fn policy(&self) -> BubblePolicy {
        self.policy
    }

    pub fn bubble_count(&self) -> usize {
        self.regions.len()
    }

    pub fn owner_of(&self, entity_id: u64) -> Option<BubbleId> {
        self.entity_owners.get(&entity_id).copied()
    }

    pub fn bubble_for_cell(&self, cell: CellCoord) -> BubbleId {
        for (&id, region) in &self.regions {
            if region.bounds.contains(cell) {
                return id;
            }
        }
        // Regions partition all of i32^3; fallback to the first region if ever queried empty.
        *self.regions.keys().next().unwrap_or(&BubbleId(1))
    }

    /// Re-evaluates bubble boundaries and emits entity handoffs for any ownership changes.
    pub fn rebalance(
        &mut self,
        grid: &SpatialGrid,
        tick: u64,
        tick_duration_us: u64,
        tick_budget_us: u64,
    ) -> RebalanceReport {
        let total_entities = grid.len();
        let global_load = if tick_budget_us > 0 {
            tick_duration_us as f32 / tick_budget_us as f32
        } else {
            0.0
        };

        let mut splits = 0usize;
        let mut merges = 0usize;

        // 1. Evaluate splits (deterministic BubbleId order).
        let occupancy = self.collect_occupancy(grid);
        let split_candidates: Vec<BubbleId> = occupancy
            .iter()
            .filter_map(|(&id, cells)| {
                let count: usize = cells.values().map(Vec::len).sum();
                let region = self.regions.get(&id)?;
                if tick.saturating_sub(region.last_changed_tick) < self.policy.cooldown_ticks {
                    return None;
                }
                let share = if total_entities > 0 {
                    count as f32 / total_entities as f32
                } else {
                    0.0
                };
                let bubble_load = global_load * share;
                let over_entities = count > self.policy.split_entity_threshold;
                let over_budget = count > self.policy.merge_entity_threshold
                    && count >= 2
                    && bubble_load > self.policy.split_tick_budget_ratio;
                if over_entities || over_budget {
                    Some(id)
                } else {
                    None
                }
            })
            .collect();

        for id in split_candidates {
            if self.regions.len() >= self.policy.max_bubbles {
                break;
            }
            if let Some(cells) = occupancy.get(&id)
                && self.try_split_region(id, cells, tick)
            {
                splits += 1;
            }
        }

        // 2. Evaluate merges of adjacent face-sharing bubbles if no split occurred on them.
        if splits == 0 && self.regions.len() > 1 {
            let occupancy = self.collect_occupancy(grid);
            let ids: Vec<BubbleId> = self.regions.keys().copied().collect();
            let mut merged_ids = BTreeSet::new();

            for i in 0..ids.len() {
                let a = ids[i];
                if merged_ids.contains(&a) {
                    continue;
                }
                let Some(reg_a) = self.regions.get(&a) else {
                    continue;
                };
                if tick.saturating_sub(reg_a.last_changed_tick) < self.policy.cooldown_ticks {
                    continue;
                }
                let count_a: usize = occupancy
                    .get(&a)
                    .map(|c| c.values().map(Vec::len).sum())
                    .unwrap_or(0);

                for &b in &ids[(i + 1)..] {
                    if merged_ids.contains(&b) {
                        continue;
                    }
                    let Some(reg_b) = self.regions.get(&b) else {
                        continue;
                    };
                    if tick.saturating_sub(reg_b.last_changed_tick) < self.policy.cooldown_ticks {
                        continue;
                    }
                    let Some(union_bounds) = reg_a.bounds.try_merge_adjacent(&reg_b.bounds) else {
                        continue;
                    };
                    let count_b: usize = occupancy
                        .get(&b)
                        .map(|c| c.values().map(Vec::len).sum())
                        .unwrap_or(0);
                    let combined = count_a + count_b;
                    let combined_load = if total_entities > 0 {
                        global_load * (combined as f32 / total_entities as f32)
                    } else {
                        0.0
                    };
                    if combined <= self.policy.merge_entity_threshold
                        && combined_load <= self.policy.merge_tick_budget_ratio
                    {
                        self.regions.remove(&a);
                        self.regions.remove(&b);
                        let new_id = self.alloc_id();
                        self.regions.insert(
                            new_id,
                            BubbleRegion {
                                bounds: union_bounds,
                                last_changed_tick: tick,
                            },
                        );
                        merged_ids.insert(a);
                        merged_ids.insert(b);
                        merges += 1;
                        break;
                    }
                }
            }
        }

        // 3. Build final bubbles and diff entity ownership for exact handoffs.
        let final_occ = self.collect_occupancy(grid);
        let mut next_owners = BTreeMap::new();
        let mut handoffs = Vec::new();
        let mut bubbles = Vec::with_capacity(self.regions.len());

        for (&id, cells) in &final_occ {
            let mut bubble = Bubble::new(id);
            for (&cell, ents) in cells {
                bubble.cells.push(cell);
                for &entity_id in ents {
                    bubble.entities.push(entity_id);
                    next_owners.insert(entity_id, id);
                    if let Some(&prev) = self.entity_owners.get(&entity_id)
                        && prev != id
                    {
                        handoffs.push(EntityHandoff {
                            entity_id,
                            from_bubble: prev,
                            to_bubble: id,
                        });
                    }
                }
            }
            bubble.entities.sort_unstable();
            bubbles.push(bubble);
        }

        handoffs.sort_by_key(|h| h.entity_id);
        self.entity_owners = next_owners;

        RebalanceReport {
            bubbles,
            splits,
            merges,
            handoffs,
        }
    }

    fn alloc_id(&mut self) -> BubbleId {
        let id = BubbleId(self.next_id);
        self.next_id = self.next_id.saturating_add(1);
        id
    }

    fn collect_occupancy(
        &self,
        grid: &SpatialGrid,
    ) -> BTreeMap<BubbleId, BTreeMap<CellCoord, Vec<u64>>> {
        let mut occ: BTreeMap<BubbleId, BTreeMap<CellCoord, Vec<u64>>> = self
            .regions
            .keys()
            .map(|&id| (id, BTreeMap::new()))
            .collect();
        for (&cell, entities) in &grid.cells {
            let bubble_id = self.bubble_for_cell(cell);
            occ.entry(bubble_id)
                .or_default()
                .insert(cell, entities.iter().copied().collect());
        }
        occ
    }

    fn try_split_region(
        &mut self,
        id: BubbleId,
        cells: &BTreeMap<CellCoord, Vec<u64>>,
        tick: u64,
    ) -> bool {
        let Some(region) = self.regions.get(&id).cloned() else {
            return false;
        };
        if cells.len() < 2 {
            // Cannot spatially split a single occupied cell.
            return false;
        }

        let mut xs = Vec::new();
        let mut ys = Vec::new();
        let mut zs = Vec::new();
        for (&c, ents) in cells {
            for _ in 0..ents.len() {
                xs.push(c.x);
                ys.push(c.y);
                zs.push(c.z);
            }
        }
        xs.sort_unstable();
        ys.sort_unstable();
        zs.sort_unstable();

        let span_x = xs
            .last()
            .unwrap_or(&0)
            .saturating_sub(*xs.first().unwrap_or(&0));
        let span_y = ys
            .last()
            .unwrap_or(&0)
            .saturating_sub(*ys.first().unwrap_or(&0));
        let span_z = zs
            .last()
            .unwrap_or(&0)
            .saturating_sub(*zs.first().unwrap_or(&0));

        // Pick longest occupied axis (deterministic tie-break: X, then Y, then Z).
        let (axis, coords) = if span_x >= span_y && span_x >= span_z {
            (0u8, &xs)
        } else if span_y >= span_z {
            (1u8, &ys)
        } else {
            (2u8, &zs)
        };

        let first = coords[0];
        let last = coords[coords.len() - 1];
        if first == last {
            return false;
        }
        let mut split_at = coords[(coords.len() - 1) / 2];
        if split_at >= last {
            split_at = last - 1;
        }

        let mut left = region.bounds;
        let mut right = region.bounds;
        match axis {
            0 => {
                left.max.x = split_at;
                right.min.x = split_at + 1;
            }
            1 => {
                left.max.y = split_at;
                right.min.y = split_at + 1;
            }
            _ => {
                left.max.z = split_at;
                right.min.z = split_at + 1;
            }
        }

        self.regions.remove(&id);
        let left_id = self.alloc_id();
        let right_id = self.alloc_id();
        self.regions.insert(
            left_id,
            BubbleRegion {
                bounds: left,
                last_changed_tick: tick,
            },
        );
        self.regions.insert(
            right_id,
            BubbleRegion {
                bounds: right,
                last_changed_tick: tick,
            },
        );
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn radius_query_finds_neighbors_deterministically_and_updates_on_move() {
        let mut grid = SpatialGrid::new(10.0);
        grid.upsert(3, Vec3::new(0.0, 0.0, 0.0));
        grid.upsert(1, Vec3::new(5.0, 0.0, 0.0));
        grid.upsert(2, Vec3::new(25.0, 0.0, 0.0));

        assert_eq!(grid.query_radius(Vec3::ZERO, 6.0), vec![1, 3]);

        grid.upsert(2, Vec3::new(3.0, 0.0, 0.0));
        assert_eq!(grid.query_radius(Vec3::ZERO, 6.0), vec![1, 2, 3]);

        grid.remove(1);
        assert_eq!(grid.query_radius(Vec3::ZERO, 6.0), vec![2, 3]);
    }

    #[test]
    fn bubbles_respect_entity_bound_and_are_deterministic() {
        let mut grid = SpatialGrid::new(10.0);
        for i in 0..10u64 {
            grid.upsert(i, Vec3::new(i as f32 * 12.0, 0.0, 0.0));
        }

        let bubbles_a = grid.partition_bubbles(3);
        let bubbles_b = grid.partition_bubbles(3);
        assert_eq!(bubbles_a, bubbles_b);
        assert_eq!(bubbles_a.len(), 4);
        assert!(bubbles_a.iter().all(|b| b.entities.len() <= 3));
        let total: usize = bubbles_a.iter().map(|b| b.entities.len()).sum();
        assert_eq!(total, 10);
    }

    #[test]
    fn dynamic_partitioner_splits_merges_with_hysteresis_and_stable_handoffs() {
        let policy = BubblePolicy {
            split_entity_threshold: 4,
            merge_entity_threshold: 2,
            split_tick_budget_ratio: 0.50,
            merge_tick_budget_ratio: 0.25,
            cooldown_ticks: 5,
            max_bubbles: 8,
        };
        let mut part = BubblePartitioner::new(policy);
        let mut grid = SpatialGrid::new(10.0);

        // 4 entities: at threshold, no split yet.
        for i in 1..=4u64 {
            grid.upsert(i, Vec3::new(i as f32 * 15.0, 0.0, 0.0));
        }
        let r0 = part.rebalance(&grid, 1, 2_000, 50_000);
        assert_eq!(r0.splits, 0);
        assert_eq!(r0.merges, 0);
        assert_eq!(part.bubble_count(), 1);
        assert!(r0.handoffs.is_empty());

        // Steady tick: no fake handoffs.
        let r1 = part.rebalance(&grid, 2, 2_000, 50_000);
        assert!(r1.handoffs.is_empty());

        // Escalate to 6 entities after cooldown -> triggers 1 split and emits handoffs.
        grid.upsert(5, Vec3::new(75.0, 0.0, 0.0));
        grid.upsert(6, Vec3::new(90.0, 0.0, 0.0));
        let r2 = part.rebalance(&grid, 6, 3_000, 50_000);
        assert_eq!(r2.splits, 1);
        assert_eq!(part.bubble_count(), 2);
        assert!(!r2.handoffs.is_empty());

        // Drop to 3 entities (inside hysteresis band: > merge(2) and <= split(4)):
        // must NOT oscillate back to 1 bubble even after cooldown.
        grid.remove(4);
        grid.remove(5);
        grid.remove(6);
        let r3 = part.rebalance(&grid, 20, 1_000, 50_000);
        assert_eq!(r3.splits, 0);
        assert_eq!(r3.merges, 0);
        assert_eq!(part.bubble_count(), 2);

        // Drop to 2 entities (<= merge threshold) + low load -> merges cleanly back to 1.
        grid.remove(3);
        let r4 = part.rebalance(&grid, 21, 1_000, 50_000);
        assert_eq!(r4.merges, 1);
        assert_eq!(part.bubble_count(), 1);
        assert_eq!(r4.handoffs.len(), 2);
    }

    #[test]
    fn load_based_split_does_not_cascade_below_merge_threshold() {
        let policy = BubblePolicy {
            split_entity_threshold: 20,
            merge_entity_threshold: 3,
            split_tick_budget_ratio: 0.40,
            merge_tick_budget_ratio: 0.20,
            cooldown_ticks: 1,
            max_bubbles: 16,
        };
        let mut part = BubblePartitioner::new(policy);
        let mut grid = SpatialGrid::new(10.0);
        for i in 1..=6u64 {
            grid.upsert(i, Vec3::new(i as f32 * 15.0, 0.0, 0.0));
        }

        // High tick duration triggers 1 split from 6 -> 3 + 3.
        let r1 = part.rebalance(&grid, 5, 40_000, 50_000);
        assert_eq!(r1.splits, 1);
        assert_eq!(part.bubble_count(), 2);

        // Even if tick duration stays high, each child has <= merge_entity_threshold (3),
        // so it must NOT cascade down to 1-entity bubbles.
        let r2 = part.rebalance(&grid, 10, 45_000, 50_000);
        assert_eq!(r2.splits, 0);
        assert_eq!(part.bubble_count(), 2);
    }
}
