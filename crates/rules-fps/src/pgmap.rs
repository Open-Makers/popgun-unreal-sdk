//! Binary 3D collision map format (`.pgmap`) and deterministic BVH for `rules-fps`.
//!
//! Format layout: `PGM1` (4-byte magic) followed by `bitcode`-encoded [`PgMap`].
//! On load, `MapGeometry::build` constructs a deterministic single-threaded BVH
//! (using `f32::total_cmp` with index tie-breaking, zero `HashMap`) so server
//! and replayer produce bit-identical capsule collisions and hitscan occlusion.

use std::cmp::Ordering;

use glam::Vec3;
use serde::{Deserialize, Serialize};
use thiserror::Error;

use crate::{Aabb, FpsMap, SpawnPoint, canonical_f32_bits};

pub const PGMAP_MAGIC: &[u8; 4] = b"PGM1";
pub const MAX_PGMAP_BYTES: usize = 32 * 1024 * 1024;
pub const MAX_TRIANGLES: usize = 500_000;

const MIN_TRI_AREA_SQ: f32 = 1e-12;
const RAY_EPSILON: f32 = 1e-5;
const COS_WALKABLE_SLOPE: f32 = std::f32::consts::FRAC_1_SQRT_2; // 45 degrees
const MAX_DEPENETRATION_ITERS: usize = 4;
const BVH_LEAF_SIZE: usize = 4;
const STEP_UP_HEIGHT: f32 = 0.35;

/// Named AABB volume inside a `.pgmap` (e.g. bomb site, capture zone, kill floor).
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize, bitcode::Encode, bitcode::Decode)]
pub struct TriggerVolume {
    pub name: String,
    pub kind: String,
    pub min: [f32; 3],
    pub max: [f32; 3],
}

/// Binary 3D map payload stored inside a `.pgmap` file.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize, bitcode::Encode, bitcode::Decode)]
pub struct PgMap {
    pub name: String,
    pub half_extent: f32,
    pub vertices: Vec<[f32; 3]>,
    pub indices: Vec<[u32; 3]>,
    pub spawns: Vec<SpawnPoint>,
    pub triggers: Vec<TriggerVolume>,
}

#[derive(Debug, Error)]
pub enum PgMapError {
    #[error("pgmap payload exceeds maximum allowed size ({0} > {MAX_PGMAP_BYTES} bytes)")]
    TooLarge(usize),
    #[error("invalid pgmap magic header (expected PGM1)")]
    InvalidMagic,
    #[error("failed to decode pgmap bitcode payload: {0}")]
    Decode(#[from] bitcode::Error),
    #[error("pgmap triangle count exceeds maximum ({0} > {MAX_TRIANGLES})")]
    TooManyTriangles(usize),
    #[error("invalid half_extent in pgmap: must be finite and > 0 (got {0})")]
    InvalidHalfExtent(f32),
    #[error("pgmap '{0}' must define at least one spawn point")]
    NoSpawns(String),
    #[error("pgmap contains non-finite vertex at index {0}")]
    InvalidVertex(usize),
    #[error("pgmap triangle {tri} references out-of-bounds vertex {index} (vertices: {len})")]
    IndexOutOfBounds { tri: usize, index: u32, len: usize },
    #[error("pgmap contains non-finite spawn point at index {0}")]
    InvalidSpawn(usize),
    #[error("pgmap contains invalid trigger volume '{0}'")]
    InvalidTrigger(String),
}

impl PgMap {
    pub fn validate(&self) -> Result<(), PgMapError> {
        if !self.half_extent.is_finite() || self.half_extent <= 0.0 {
            return Err(PgMapError::InvalidHalfExtent(self.half_extent));
        }
        if self.indices.len() > MAX_TRIANGLES {
            return Err(PgMapError::TooManyTriangles(self.indices.len()));
        }
        if self.spawns.is_empty() {
            return Err(PgMapError::NoSpawns(self.name.clone()));
        }
        for (i, v) in self.vertices.iter().enumerate() {
            if !v.iter().all(|c| c.is_finite()) {
                return Err(PgMapError::InvalidVertex(i));
            }
        }
        let vlen = self.vertices.len();
        for (tri, idx) in self.indices.iter().enumerate() {
            for &index in idx {
                if (index as usize) >= vlen {
                    return Err(PgMapError::IndexOutOfBounds {
                        tri,
                        index,
                        len: vlen,
                    });
                }
            }
        }
        for (i, s) in self.spawns.iter().enumerate() {
            if !s.position.iter().all(|c| c.is_finite()) {
                return Err(PgMapError::InvalidSpawn(i));
            }
        }
        for tr in &self.triggers {
            if !tr.min.iter().chain(tr.max.iter()).all(|c| c.is_finite())
                || tr.min[0] > tr.max[0]
                || tr.min[1] > tr.max[1]
                || tr.min[2] > tr.max[2]
            {
                return Err(PgMapError::InvalidTrigger(tr.name.clone()));
            }
        }
        Ok(())
    }

    pub fn encode(&self) -> Result<Vec<u8>, PgMapError> {
        self.validate()?;
        let body = bitcode::encode(self);
        let total = PGMAP_MAGIC.len() + body.len();
        if total > MAX_PGMAP_BYTES {
            return Err(PgMapError::TooLarge(total));
        }
        let mut out = Vec::with_capacity(total);
        out.extend_from_slice(PGMAP_MAGIC);
        out.extend_from_slice(&body);
        Ok(out)
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, PgMapError> {
        if bytes.len() > MAX_PGMAP_BYTES {
            return Err(PgMapError::TooLarge(bytes.len()));
        }
        if bytes.len() < PGMAP_MAGIC.len() || &bytes[..4] != PGMAP_MAGIC {
            return Err(PgMapError::InvalidMagic);
        }
        let map: Self = bitcode::decode(&bytes[4..])?;
        map.validate()?;
        Ok(map)
    }

    /// Deterministic FNV-1a 64-bit content hash over geometry, spawns and triggers.
    pub fn content_hash(&self) -> u64 {
        let mut h: u64 = 0xcbf2_9ce4_8422_2325;
        let mut feed = |bytes: &[u8]| {
            for &b in bytes {
                h ^= u64::from(b);
                h = h.wrapping_mul(0x0100_0000_01b3);
            }
        };
        feed(PGMAP_MAGIC);
        feed(&(self.name.len() as u64).to_le_bytes());
        feed(self.name.as_bytes());
        feed(&canonical_f32_bits(self.half_extent).to_le_bytes());
        feed(&(self.vertices.len() as u64).to_le_bytes());
        for v in &self.vertices {
            for &c in v {
                feed(&canonical_f32_bits(c).to_le_bytes());
            }
        }
        feed(&(self.indices.len() as u64).to_le_bytes());
        for tri in &self.indices {
            for &idx in tri {
                feed(&idx.to_le_bytes());
            }
        }
        feed(&(self.spawns.len() as u64).to_le_bytes());
        for s in &self.spawns {
            for &c in &s.position {
                feed(&canonical_f32_bits(c).to_le_bytes());
            }
            feed(&[s.team]);
        }
        feed(&(self.triggers.len() as u64).to_le_bytes());
        for t in &self.triggers {
            feed(&(t.name.len() as u64).to_le_bytes());
            feed(t.name.as_bytes());
            feed(&(t.kind.len() as u64).to_le_bytes());
            feed(t.kind.as_bytes());
            for &c in t.min.iter().chain(t.max.iter()) {
                feed(&canonical_f32_bits(c).to_le_bytes());
            }
        }
        h
    }

    /// Converts a legacy TOML [`FpsMap`] (floor + solid AABBs) into a triangle-mesh [`PgMap`].
    pub fn from_fps_map(map: &FpsMap) -> Self {
        let mut vertices = Vec::new();
        let mut indices = Vec::new();
        let e = map.half_extent;
        // Floor quad at y = 0 facing +Y.
        let base = vertices.len() as u32;
        vertices.extend_from_slice(&[[-e, 0.0, -e], [e, 0.0, -e], [e, 0.0, e], [-e, 0.0, e]]);
        indices.push([base, base + 2, base + 1]);
        indices.push([base, base + 3, base + 2]);

        for obs in &map.obstacles {
            append_box(&mut vertices, &mut indices, obs);
        }
        Self {
            name: map.name.clone(),
            half_extent: map.half_extent,
            vertices,
            indices,
            spawns: map.spawns.clone(),
            triggers: Vec::new(),
        }
    }
}

fn append_box(vertices: &mut Vec<[f32; 3]>, indices: &mut Vec<[u32; 3]>, b: &Aabb) {
    let [x0, y0, z0] = b.min;
    let [x1, y1, z1] = b.max;
    let i = vertices.len() as u32;
    vertices.extend_from_slice(&[
        [x0, y0, z0],
        [x1, y0, z0],
        [x1, y1, z0],
        [x0, y1, z0],
        [x0, y0, z1],
        [x1, y0, z1],
        [x1, y1, z1],
        [x0, y1, z1],
    ]);
    // 12 outward-facing triangles (CCW from outside).
    let faces = [
        [i, i + 2, i + 1],
        [i, i + 3, i + 2],
        [i + 4, i + 5, i + 6],
        [i + 4, i + 6, i + 7],
        [i, i + 1, i + 5],
        [i, i + 5, i + 4],
        [i + 3, i + 7, i + 6],
        [i + 3, i + 6, i + 2],
        [i, i + 4, i + 7],
        [i, i + 7, i + 3],
        [i + 1, i + 2, i + 6],
        [i + 1, i + 6, i + 5],
    ];
    indices.extend_from_slice(&faces);
}

#[derive(Clone, Copy, Debug)]
struct Bounds {
    min: Vec3,
    max: Vec3,
}

impl Bounds {
    fn empty() -> Self {
        Self {
            min: Vec3::splat(f32::INFINITY),
            max: Vec3::splat(f32::NEG_INFINITY),
        }
    }

    fn expand_point(&mut self, p: Vec3) {
        self.min = self.min.min(p);
        self.max = self.max.max(p);
    }

    fn expand_bounds(&mut self, other: Bounds) {
        self.min = self.min.min(other.min);
        self.max = self.max.max(other.max);
    }

    fn overlaps(&self, other: Bounds) -> bool {
        self.min.x <= other.max.x
            && self.max.x >= other.min.x
            && self.min.y <= other.max.y
            && self.max.y >= other.min.y
            && self.min.z <= other.max.z
            && self.max.z >= other.min.z
    }

    fn ray_hit(&self, origin: Vec3, inv_dir: Vec3, max_dist: f32) -> bool {
        let t1 = (self.min - origin) * inv_dir;
        let t2 = (self.max - origin) * inv_dir;
        let tmin = t1.min(t2).max_element().max(0.0);
        let tmax = t1.max(t2).min_element().min(max_dist);
        tmax >= tmin
    }
}

#[derive(Clone, Copy, Debug)]
struct Tri {
    a: Vec3,
    b: Vec3,
    c: Vec3,
    normal: Vec3,
    bounds: Bounds,
    centroid: Vec3,
}

#[derive(Clone, Copy, Debug)]
struct BvhNode {
    bounds: Bounds,
    /// When `count > 0`, leaf range is `start..(start + count)` in `triangles`.
    /// When `count == 0`, internal node with children `start` (left) and `right`.
    start: u32,
    right: u32,
    count: u32,
}

/// Deterministic BVH-accelerated 3D collision geometry built from a [`PgMap`].
#[derive(Clone, Debug)]
pub struct MapGeometry {
    pub content_hash: u64,
    pub half_extent: f32,
    pub triggers: Vec<TriggerVolume>,
    triangles: Vec<Tri>,
    nodes: Vec<BvhNode>,
}

impl PartialEq for MapGeometry {
    fn eq(&self, other: &Self) -> bool {
        self.content_hash == other.content_hash
    }
}

impl MapGeometry {
    pub fn build(map: &PgMap) -> Result<Self, PgMapError> {
        map.validate()?;
        let content_hash = map.content_hash();

        let mut triangles = Vec::with_capacity(map.indices.len());
        for &[i0, i1, i2] in &map.indices {
            let a = Vec3::from_array(map.vertices[i0 as usize]);
            let b = Vec3::from_array(map.vertices[i1 as usize]);
            let c = Vec3::from_array(map.vertices[i2 as usize]);
            let cross = (b - a).cross(c - a);
            let area_sq = cross.length_squared();
            if !area_sq.is_finite() || area_sq <= MIN_TRI_AREA_SQ {
                continue;
            }
            let normal = cross / area_sq.sqrt();
            let mut bounds = Bounds::empty();
            bounds.expand_point(a);
            bounds.expand_point(b);
            bounds.expand_point(c);
            triangles.push(Tri {
                a,
                b,
                c,
                normal,
                bounds,
                centroid: (a + b + c) * (1.0 / 3.0),
            });
        }

        let mut order: Vec<usize> = (0..triangles.len()).collect();
        let mut nodes = Vec::new();
        if !order.is_empty() {
            build_node(&triangles, &mut order, &mut nodes);
        }
        let ordered_tris: Vec<Tri> = order.into_iter().map(|idx| triangles[idx]).collect();

        Ok(Self {
            content_hash,
            half_extent: map.half_extent,
            triggers: map.triggers.clone(),
            triangles: ordered_tris,
            nodes,
        })
    }

    pub fn triangle_count(&self) -> usize {
        self.triangles.len()
    }

    /// Returns the nearest hit distance `t` in `(RAY_EPSILON, max_dist]` against the 3D mesh.
    pub fn raycast(&self, origin: Vec3, dir: Vec3, max_dist: f32) -> Option<f32> {
        if self.nodes.is_empty() || !origin.is_finite() || !dir.is_finite() || max_dist <= 0.0 {
            return None;
        }
        let inv_dir = Vec3::new(
            if dir.x.abs() > 1e-12 {
                1.0 / dir.x
            } else {
                f32::INFINITY
            },
            if dir.y.abs() > 1e-12 {
                1.0 / dir.y
            } else {
                f32::INFINITY
            },
            if dir.z.abs() > 1e-12 {
                1.0 / dir.z
            } else {
                f32::INFINITY
            },
        );
        let mut best = max_dist;
        let mut hit = false;
        let mut stack = [0u32; 64];
        let mut sp = 1usize;
        stack[0] = 0;

        while sp > 0 {
            sp -= 1;
            let node = &self.nodes[stack[sp] as usize];
            if !node.bounds.ray_hit(origin, inv_dir, best) {
                continue;
            }
            if node.count > 0 {
                let start = node.start as usize;
                let end = start + node.count as usize;
                for tri in &self.triangles[start..end] {
                    if let Some(t) = ray_triangle(origin, dir, tri, best) {
                        best = t;
                        hit = true;
                    }
                }
            } else if sp + 2 <= stack.len() {
                stack[sp] = node.start;
                stack[sp + 1] = node.right;
                sp += 2;
            }
        }
        hit.then_some(best)
    }

    /// Resolves a vertical player capsule (`pos` at feet) against the 3D triangle mesh.
    /// Supports walkable slopes (<= 45 deg), wall sliding, step-up (`STEP_UP_HEIGHT`),
    /// capped depenetration iterations, and finite-value guards.
    pub fn resolve_capsule(
        &self,
        pos: &mut Vec3,
        vel: &mut Vec3,
        grounded: &mut bool,
        radius: f32,
        height: f32,
    ) {
        if self.nodes.is_empty() || !pos.is_finite() || !vel.is_finite() {
            return;
        }
        let prev_pos = *pos;
        *grounded = false;

        let mut candidates = Vec::with_capacity(32);
        let mut hit_steep_wall = false;

        for _ in 0..MAX_DEPENETRATION_ITERS {
            let cap_bounds = capsule_bounds(*pos, radius, height);
            candidates.clear();
            self.query_bounds(cap_bounds, &mut candidates);

            let mut any_push = false;
            for &tri_idx in &candidates {
                let tri = &self.triangles[tri_idx];
                if let Some((push, normal)) = capsule_triangle_push(*pos, radius, height, tri) {
                    *pos += push;
                    any_push = true;
                    if normal.y >= COS_WALKABLE_SLOPE {
                        *grounded = true;
                        if vel.y < 0.0 {
                            vel.y = 0.0;
                        }
                    } else {
                        hit_steep_wall = true;
                        let vn = vel.dot(normal);
                        if vn < 0.0 {
                            *vel -= normal * vn;
                        }
                    }
                }
            }
            if !any_push {
                break;
            }
        }

        // Step-up: if a steep wall blocked horizontal motion, test stepping up by STEP_UP_HEIGHT.
        if hit_steep_wall && vel.y <= 0.5 {
            let mut stepped = prev_pos + Vec3::new(0.0, STEP_UP_HEIGHT, 0.0);
            let mut step_vel = *vel;
            let mut step_grounded = false;
            for _ in 0..MAX_DEPENETRATION_ITERS {
                let cap_bounds = capsule_bounds(stepped, radius, height);
                candidates.clear();
                self.query_bounds(cap_bounds, &mut candidates);
                let mut pushed = false;
                for &tri_idx in &candidates {
                    let tri = &self.triangles[tri_idx];
                    if let Some((push, normal)) =
                        capsule_triangle_push(stepped, radius, height, tri)
                    {
                        stepped += push;
                        pushed = true;
                        if normal.y >= COS_WALKABLE_SLOPE {
                            step_grounded = true;
                        }
                    }
                }
                if !pushed {
                    break;
                }
            }
            let base_horiz =
                Vec3::new(pos.x - prev_pos.x, 0.0, pos.z - prev_pos.z).length_squared();
            let step_horiz =
                Vec3::new(stepped.x - prev_pos.x, 0.0, stepped.z - prev_pos.z).length_squared();
            if stepped.is_finite()
                && step_horiz + 1e-4 < base_horiz.max(1e-4)
                && let Some(floor_t) = self.raycast(
                    stepped + Vec3::new(0.0, radius, 0.0),
                    Vec3::NEG_Y,
                    STEP_UP_HEIGHT + radius + 0.05,
                )
            {
                let landed_y = (stepped.y + radius) - floor_t;
                if landed_y > prev_pos.y && landed_y <= prev_pos.y + STEP_UP_HEIGHT + 0.02 {
                    *pos = Vec3::new(stepped.x, landed_y, stepped.z);
                    step_vel.y = step_vel.y.max(0.0);
                    *vel = step_vel;
                    *grounded = step_grounded || true;
                }
            }
        }

        if !pos.is_finite() {
            *pos = prev_pos;
            *vel = Vec3::ZERO;
        }
    }

    /// Returns `true` when standing up from `crouch_height` to `stand_height` at `pos` is not
    /// blocked by overhead geometry (`normal.y < -0.5` downward push on the standing capsule).
    pub fn can_stand_up(
        &self,
        pos: Vec3,
        radius: f32,
        crouch_height: f32,
        stand_height: f32,
    ) -> bool {
        let test_r = (radius - 0.02).max(0.05);
        if stand_height <= crouch_height || stand_height <= 2.0 * test_r {
            return true;
        }
        let mut query = capsule_bounds(pos, test_r, stand_height);
        query.min.y = query.min.y.max(pos.y + crouch_height - test_r);
        let mut candidates = Vec::new();
        self.query_bounds(query, &mut candidates);
        for &tri_idx in &candidates {
            let tri = &self.triangles[tri_idx];
            if let Some((_push, normal)) = capsule_triangle_push(pos, test_r, stand_height, tri)
                && normal.y < -0.5
            {
                return false;
            }
        }
        true
    }

    fn query_bounds(&self, query: Bounds, out: &mut Vec<usize>) {
        if self.nodes.is_empty() {
            return;
        }
        let mut stack = [0u32; 64];
        let mut sp = 1usize;
        stack[0] = 0;

        while sp > 0 {
            sp -= 1;
            let node = &self.nodes[stack[sp] as usize];
            if !node.bounds.overlaps(query) {
                continue;
            }
            if node.count > 0 {
                let start = node.start as usize;
                let end = start + node.count as usize;
                for (offset, tri) in self.triangles[start..end].iter().enumerate() {
                    if tri.bounds.overlaps(query) {
                        out.push(start + offset);
                    }
                }
            } else if sp + 2 <= stack.len() {
                stack[sp] = node.start;
                stack[sp + 1] = node.right;
                sp += 2;
            }
        }
    }
}

fn build_node(tris: &[Tri], order: &mut [usize], nodes: &mut Vec<BvhNode>) -> u32 {
    let node_idx = nodes.len() as u32;
    let mut bounds = Bounds::empty();
    let mut centroid_bounds = Bounds::empty();
    for &idx in order.iter() {
        bounds.expand_bounds(tris[idx].bounds);
        centroid_bounds.expand_point(tris[idx].centroid);
    }

    if order.len() <= BVH_LEAF_SIZE {
        nodes.push(BvhNode {
            bounds,
            start: 0, // patched below when leaf order is finalized
            right: 0,
            count: order.len() as u32,
        });
        return node_idx;
    }

    let extent = centroid_bounds.max - centroid_bounds.min;
    let axis = if extent.x >= extent.y && extent.x >= extent.z {
        0
    } else if extent.y >= extent.z {
        1
    } else {
        2
    };

    // Deterministic sort with original index tie-break.
    order.sort_by(|&lhs, &rhs| {
        let la = tris[lhs].centroid.to_array()[axis];
        let ra = tris[rhs].centroid.to_array()[axis];
        match la.total_cmp(&ra) {
            Ordering::Equal => lhs.cmp(&rhs),
            ord => ord,
        }
    });

    let mid = order.len() / 2;
    nodes.push(BvhNode {
        bounds,
        start: 0,
        right: 0,
        count: 0,
    });
    let (left_slice, right_slice) = order.split_at_mut(mid);
    let left_child = build_node_offset(tris, left_slice, nodes, 0);
    let right_child = build_node_offset(tris, right_slice, nodes, mid as u32);
    nodes[node_idx as usize].start = left_child;
    nodes[node_idx as usize].right = right_child;
    node_idx
}

fn build_node_offset(
    tris: &[Tri],
    order: &mut [usize],
    nodes: &mut Vec<BvhNode>,
    base_offset: u32,
) -> u32 {
    let node_idx = nodes.len() as u32;
    let mut bounds = Bounds::empty();
    let mut centroid_bounds = Bounds::empty();
    for &idx in order.iter() {
        bounds.expand_bounds(tris[idx].bounds);
        centroid_bounds.expand_point(tris[idx].centroid);
    }

    if order.len() <= BVH_LEAF_SIZE {
        nodes.push(BvhNode {
            bounds,
            start: base_offset,
            right: 0,
            count: order.len() as u32,
        });
        return node_idx;
    }

    let extent = centroid_bounds.max - centroid_bounds.min;
    let axis = if extent.x >= extent.y && extent.x >= extent.z {
        0
    } else if extent.y >= extent.z {
        1
    } else {
        2
    };

    order.sort_by(|&lhs, &rhs| {
        let la = tris[lhs].centroid.to_array()[axis];
        let ra = tris[rhs].centroid.to_array()[axis];
        match la.total_cmp(&ra) {
            Ordering::Equal => lhs.cmp(&rhs),
            ord => ord,
        }
    });

    let mid = order.len() / 2;
    nodes.push(BvhNode {
        bounds,
        start: 0,
        right: 0,
        count: 0,
    });
    let (left_slice, right_slice) = order.split_at_mut(mid);
    let left_child = build_node_offset(tris, left_slice, nodes, base_offset);
    let right_child = build_node_offset(tris, right_slice, nodes, base_offset + mid as u32);
    nodes[node_idx as usize].start = left_child;
    nodes[node_idx as usize].right = right_child;
    node_idx
}

fn capsule_bounds(pos: Vec3, radius: f32, height: f32) -> Bounds {
    let pad = radius + 0.05;
    Bounds {
        min: Vec3::new(pos.x - pad, pos.y - 0.05, pos.z - pad),
        max: Vec3::new(pos.x + pad, pos.y + height + 0.05, pos.z + pad),
    }
}

/// Möller–Trumbore ray-triangle intersection (two-sided) returning `t` in `(RAY_EPSILON, max_dist]`.
fn ray_triangle(origin: Vec3, dir: Vec3, tri: &Tri, max_dist: f32) -> Option<f32> {
    let e1 = tri.b - tri.a;
    let e2 = tri.c - tri.a;
    let pvec = dir.cross(e2);
    let det = e1.dot(pvec);
    if det.abs() < 1e-8 {
        return None;
    }
    let inv_det = 1.0 / det;
    let tvec = origin - tri.a;
    let u = tvec.dot(pvec) * inv_det;
    if !(0.0..=1.0).contains(&u) {
        return None;
    }
    let qvec = tvec.cross(e1);
    let v = dir.dot(qvec) * inv_det;
    if v < 0.0 || u + v > 1.0 {
        return None;
    }
    let t = e2.dot(qvec) * inv_det;
    (t > RAY_EPSILON && t <= max_dist).then_some(t)
}

/// Computes the minimum push-out vector `(push, normal)` for a vertical capsule against `tri`.
fn capsule_triangle_push(pos: Vec3, radius: f32, height: f32, tri: &Tri) -> Option<(Vec3, Vec3)> {
    let seg_a = pos + Vec3::new(0.0, radius, 0.0);
    let seg_b = pos + Vec3::new(0.0, (height - radius).max(radius), 0.0);

    // Sample the vertical capsule axis: endpoints + intersection of axis line with triangle plane.
    let mut best_dist_sq = f32::INFINITY;
    let mut best_seg_pt = seg_a;
    let mut best_tri_pt = tri.a;

    let mut consider = |seg_pt: Vec3| {
        let tri_pt = closest_point_on_triangle(seg_pt, tri.a, tri.b, tri.c);
        let d_sq = (seg_pt - tri_pt).length_squared();
        if d_sq < best_dist_sq {
            best_dist_sq = d_sq;
            best_seg_pt = seg_pt;
            best_tri_pt = tri_pt;
        }
    };

    consider(seg_a);
    consider(seg_b);
    let seg_dir = seg_b - seg_a;
    let denom = seg_dir.dot(tri.normal);
    if denom.abs() > 1e-6 {
        let t = (tri.a - seg_a).dot(tri.normal) / denom;
        let clamped = t.clamp(0.0, 1.0);
        consider(seg_a + seg_dir * clamped);
    }
    // Also project triangle centroid onto the vertical segment for steep/horizontal walls.
    let mid_y = tri.centroid.y.clamp(seg_a.y, seg_b.y);
    consider(Vec3::new(seg_a.x, mid_y, seg_a.z));

    let r_sq = radius * radius;
    if best_dist_sq >= r_sq {
        return None;
    }

    let delta = best_seg_pt - best_tri_pt;
    let dist = best_dist_sq.sqrt();
    let normal = if dist > 1e-6 {
        delta / dist
    } else if tri.normal.y >= 0.0 {
        tri.normal
    } else {
        -tri.normal
    };
    let penetration = radius - dist;
    Some((normal * penetration, normal))
}

/// Exact closest point on triangle `(a, b, c)` to point `p` (Ericson, Real-Time Collision Detection).
fn closest_point_on_triangle(p: Vec3, a: Vec3, b: Vec3, c: Vec3) -> Vec3 {
    let ab = b - a;
    let ac = c - a;
    let ap = p - a;
    let d1 = ab.dot(ap);
    let d2 = ac.dot(ap);
    if d1 <= 0.0 && d2 <= 0.0 {
        return a;
    }

    let bp = p - b;
    let d3 = ab.dot(bp);
    let d4 = ac.dot(bp);
    if d3 >= 0.0 && d4 <= d3 {
        return b;
    }

    let vc = d1 * d4 - d3 * d2;
    if vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 {
        let v = d1 / (d1 - d3);
        return a + ab * v;
    }

    let cp = p - c;
    let d5 = ab.dot(cp);
    let d6 = ac.dot(cp);
    if d6 >= 0.0 && d5 <= d6 {
        return c;
    }

    let vb = d5 * d2 - d1 * d6;
    if vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 {
        let w = d2 / (d2 - d6);
        return a + ac * w;
    }

    let va = d3 * d6 - d5 * d4;
    if va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0 {
        let w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return b + (c - b) * w;
    }

    let denom = 1.0 / (va + vb + vc);
    let v = vb * denom;
    let w = vc * denom;
    a + ab * v + ac * w
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ramp_pgmap() -> PgMap {
        // Flat floor at y=0 plus a 20-degree ramp from z=0..6 rising to y=2.
        PgMap {
            name: "ramp_test".into(),
            half_extent: 40.0,
            vertices: vec![
                [-20.0, 0.0, -20.0],
                [20.0, 0.0, -20.0],
                [20.0, 0.0, 20.0],
                [-20.0, 0.0, 20.0],
                // Ramp (walkable ~18.4 deg)
                [-4.0, 0.0, 0.0],
                [4.0, 0.0, 0.0],
                [4.0, 2.0, -6.0],
                [-4.0, 2.0, -6.0],
                // Vertical wall at z = -10
                [-5.0, 0.0, -10.0],
                [5.0, 0.0, -10.0],
                [5.0, 4.0, -10.0],
                [-5.0, 4.0, -10.0],
            ],
            indices: vec![
                [0, 2, 1],
                [0, 3, 2],
                [4, 5, 6],
                [4, 6, 7],
                [8, 9, 10],
                [8, 10, 11],
            ],
            spawns: vec![SpawnPoint {
                position: [0.0, 0.1, 5.0],
                team: 0,
            }],
            triggers: vec![TriggerVolume {
                name: "site_a".into(),
                kind: "bomb_site".into(),
                min: [-2.0, 0.0, -8.0],
                max: [2.0, 3.0, -4.0],
            }],
        }
    }

    #[test]
    fn pgmap_encode_decode_roundtrip_and_hash_stability() {
        let map = ramp_pgmap();
        let bytes = map.encode().unwrap();
        assert_eq!(&bytes[..4], PGMAP_MAGIC);
        let decoded = PgMap::decode(&bytes).unwrap();
        assert_eq!(decoded, map);
        assert_eq!(decoded.content_hash(), map.content_hash());
    }

    #[test]
    fn pgmap_rejects_bad_magic_and_out_of_bounds_indices() {
        assert!(matches!(
            PgMap::decode(b"NOPE1234"),
            Err(PgMapError::InvalidMagic)
        ));
        let mut bad = ramp_pgmap();
        bad.indices.push([0, 1, 999]);
        assert!(matches!(
            bad.encode(),
            Err(PgMapError::IndexOutOfBounds { .. })
        ));
    }

    #[test]
    fn bvh_raycast_blocks_through_wall_and_is_deterministic() {
        let map = ramp_pgmap();
        let g1 = MapGeometry::build(&map).unwrap();
        let g2 = MapGeometry::build(&map).unwrap();
        assert_eq!(g1.content_hash, g2.content_hash);
        assert_eq!(g1.triangle_count(), 6);

        let hit = g1
            .raycast(Vec3::new(0.0, 2.5, -5.0), Vec3::new(0.0, 0.0, -1.0), 50.0)
            .expect("ray should hit vertical wall at z=-10");
        assert!((hit - 5.0).abs() < 1e-3, "expected t=5.0, got {hit}");

        assert!(
            g1.raycast(Vec3::new(0.0, 2.5, -5.0), Vec3::new(0.0, 0.0, 1.0), 50.0)
                .is_none()
        );
    }

    #[test]
    fn capsule_walks_up_ramp_and_stops_at_wall() {
        let geom = MapGeometry::build(&ramp_pgmap()).unwrap();
        let mut pos = Vec3::new(0.0, 0.5, -3.0);
        let mut vel = Vec3::new(0.0, -2.0, -4.0);
        let mut grounded = false;
        geom.resolve_capsule(&mut pos, &mut vel, &mut grounded, 0.4, 1.8);
        assert!(grounded, "capsule on walkable ramp must be grounded");
        assert!(
            pos.y >= 0.95,
            "capsule should sit on ramp surface (~1.0), got y={}",
            pos.y
        );

        let mut wall_pos = Vec3::new(0.0, 0.1, -9.8);
        let mut wall_vel = Vec3::new(0.0, 0.0, -5.0);
        let mut wall_grounded = false;
        geom.resolve_capsule(&mut wall_pos, &mut wall_vel, &mut wall_grounded, 0.4, 1.8);
        assert!(
            wall_pos.z >= -9.61,
            "capsule must be pushed out of wall at z=-10, got z={}",
            wall_pos.z
        );
    }

    #[test]
    fn can_stand_up_detects_low_ceiling_and_ignores_vertical_wall() {
        let low_ceiling = PgMap {
            name: "low_ceiling".into(),
            half_extent: 20.0,
            vertices: vec![
                [-2.0, 1.50, -2.0],
                [2.0, 1.50, -2.0],
                [2.0, 1.50, 2.0],
                [-2.0, 1.50, 2.0],
            ],
            indices: vec![[0, 1, 2], [0, 2, 3]],
            spawns: vec![SpawnPoint {
                position: [0.0, 0.0, 0.0],
                team: 0,
            }],
            triggers: Vec::new(),
        };
        let geom_low = MapGeometry::build(&low_ceiling).unwrap();
        assert!(
            !geom_low.can_stand_up(Vec3::ZERO, 0.35, 1.25, 1.80),
            "overhead ceiling at y=1.50 must block standing up to 1.80"
        );

        let wall_and_high_ceiling = PgMap {
            name: "wall_high_ceiling".into(),
            half_extent: 20.0,
            vertices: vec![
                // Vertical wall at x = 0.35
                [0.35, 0.0, -2.0],
                [0.35, 2.40, -2.0],
                [0.35, 2.40, 2.0],
                [0.35, 0.0, 2.0],
                // High ceiling at y = 2.40
                [-2.0, 2.40, -2.0],
                [2.0, 2.40, -2.0],
                [2.0, 2.40, 2.0],
                [-2.0, 2.40, 2.0],
            ],
            indices: vec![[0, 1, 2], [0, 2, 3], [4, 5, 6], [4, 6, 7]],
            spawns: vec![SpawnPoint {
                position: [0.0, 0.0, 0.0],
                team: 0,
            }],
            triggers: Vec::new(),
        };
        let geom_high = MapGeometry::build(&wall_and_high_ceiling).unwrap();
        assert!(
            geom_high.can_stand_up(Vec3::ZERO, 0.35, 1.25, 1.80),
            "vertical wall at x=0.35 and high ceiling at y=2.40 must not block standing up"
        );
    }
}
