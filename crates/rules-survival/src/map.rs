//! Survival island generator preset loaded from a `.toml` map file.
//!
//! Only island-specific layout data lives in the preset (island center, radial
//! biome thresholds, spawn beach cove, freshwater stream, shipwreck, flotsam
//! spots, player spawn, and NPC/animal spawn specs). Engine constants
//! (`CHUNK_SIZE`, `CHUNK_HEIGHT`, `SEA_LEVEL`, item/entity IDs, day/weather
//! timing) and per-instance settings (`world_seed`, `world_radius_chunks`) stay
//! outside the preset.

use serde::{Deserialize, Serialize};
use sim::Fnv1a64;

use crate::chunks::{CHUNK_HEIGHT, SEA_LEVEL};

/// Deterministic terrain/entity generator algorithm version.
///
/// Bump whenever the generation algorithm output changes for the same preset so
/// `SurvivalMap::content_hash()` invalidates incompatible `WorldSave` files.
pub const GENERATOR_VERSION: u32 = 1;

/// Radial island shape and biome band thresholds.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct IslandShape {
    pub center: [i32; 2],
    pub coast_warp_coarse: u64,
    pub coast_warp_fine: u64,
    pub mountain_radius: i32,
    pub mountain_base_offset: i32,
    pub mountain_peak_rise: i32,
    pub mountain_max_offset: i32,
    pub jungle_radius: i32,
    pub jungle_base_offset: i32,
    pub jungle_rise: i32,
    pub jungle_max_offset: i32,
    pub palm_grove_radius: i32,
    pub beach_inner_radius: i32,
    pub beach_radius: i32,
    pub lagoon_radius: i32,
    pub reef_radius: i32,
}

/// Protected spawn beach cove, lagoon transition, tree clearance, and native safe box.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SpawnCove {
    pub x_min: i32,
    pub x_max: i32,
    pub z_min: i32,
    pub z_max: i32,
    pub shore_z: i32,
    pub lagoon_edge_x_min: i32,
    pub lagoon_edge_x_max: i32,
    pub lagoon_edge_z: i32,
    pub tree_clear_x_min: i32,
    pub tree_clear_x_max: i32,
    pub tree_clear_z_min: i32,
    pub tree_clear_z_max: i32,
    pub native_safe_x: [f32; 2],
    pub native_safe_z: [f32; 2],
}

/// Player initial spawn anchor, slot spacing, and default facing yaw.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PlayerSpawn {
    pub origin: [i32; 2],
    pub slot_step: [i32; 2],
    pub initial_yaw: f32,
    pub fallback_pos: [f32; 3],
}

/// Freshwater stream polyline and squared-distance thresholds (in blocks²).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct StreamPreset {
    pub waypoints: Vec<[i32; 2]>,
    pub bed_radius_sq: i64,
    pub bank_radius_sq: i64,
    pub flow_radius_sq: i64,
    pub clearance_radius_sq: i64,
}

/// Optional beached shipwreck footprint and fixed prop coordinates.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct WreckPreset {
    pub footprint_x: [i32; 2],
    pub footprint_z: [i32; 2],
    pub step1_max: [i32; 2],
    pub step2_max: [i32; 2],
    pub origin: [i32; 3],
    pub chests: Vec<[i32; 3]>,
    pub lantern: Option<[i32; 3]>,
    pub cannons: Vec<[i32; 3]>,
}

/// Deterministic NPC / fauna spawn specification.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct NpcSpawnSpec {
    pub slot: u16,
    pub kind: u8,
    pub team: u8,
    pub x: f32,
    pub z: f32,
    pub radius: f32,
    pub max_hp: f32,
    pub min_tier: u8,
    pub weapon: u8,
}

/// Precomputed stream segment for hot per-column distance and flow queries.
#[derive(Debug, Clone, Copy, PartialEq)]
struct StreamSegment {
    ax: i64,
    az: i64,
    vx: i64,
    vz: i64,
    len2: i64,
    dir_x: f32,
    dir_z: f32,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSurvivalMap {
    name: String,
    island: IslandShape,
    spawn_cove: SpawnCove,
    player_spawn: PlayerSpawn,
    stream: StreamPreset,
    wreck: Option<WreckPreset>,
    flotsam_spots: Vec<[i32; 3]>,
    npcs: Vec<NpcSpawnSpec>,
}

/// Validated survival island generator preset with precomputed lookup geometry.
#[derive(Debug, Clone, PartialEq)]
pub struct SurvivalMap {
    pub name: String,
    pub island: IslandShape,
    pub spawn_cove: SpawnCove,
    pub player_spawn: PlayerSpawn,
    pub stream: StreamPreset,
    pub wreck: Option<WreckPreset>,
    pub flotsam_spots: Vec<[i32; 3]>,
    pub npcs: Vec<NpcSpawnSpec>,
    stream_segments: Vec<StreamSegment>,
    stream_bbox: Option<(i32, i32, i32, i32)>,
    content_hash_cached: u64,
}

impl SurvivalMap {
    /// Parse a survival island preset from TOML, validate it, and precompute
    /// hot-path lookup tables and the canonical content hash.
    pub fn from_toml(src: &str) -> Result<Self, String> {
        let raw: RawSurvivalMap =
            toml::from_str(src).map_err(|e| format!("survival map TOML parse error: {e}"))?;
        let map = Self::from_raw(raw);
        map.validate()?;
        Ok(map)
    }

    fn from_raw(raw: RawSurvivalMap) -> Self {
        let mut stream_segments = Vec::with_capacity(raw.stream.waypoints.len().saturating_sub(1));
        for seg in raw.stream.waypoints.windows(2) {
            let ax = i64::from(seg[0][0]);
            let az = i64::from(seg[0][1]);
            let bx = i64::from(seg[1][0]);
            let bz = i64::from(seg[1][1]);
            let vx = bx - ax;
            let vz = bz - az;
            let len2 = vx * vx + vz * vz;
            let len = (len2 as f32).sqrt().max(1.0);
            stream_segments.push(StreamSegment {
                ax,
                az,
                vx,
                vz,
                len2,
                dir_x: vx as f32 / len,
                dir_z: vz as f32 / len,
            });
        }

        let max_r2 = raw
            .stream
            .bed_radius_sq
            .max(raw.stream.bank_radius_sq)
            .max(raw.stream.flow_radius_sq)
            .max(raw.stream.clearance_radius_sq)
            .max(0);
        let pad = ((max_r2 as f64).sqrt().ceil() as i32) + 1;
        let stream_bbox = if stream_segments.is_empty() {
            None
        } else {
            let mut min_x = i32::MAX;
            let mut max_x = i32::MIN;
            let mut min_z = i32::MAX;
            let mut max_z = i32::MIN;
            for &[wx, wz] in &raw.stream.waypoints {
                min_x = min_x.min(wx);
                max_x = max_x.max(wx);
                min_z = min_z.min(wz);
                max_z = max_z.max(wz);
            }
            Some((
                min_x.saturating_sub(pad),
                max_x.saturating_add(pad),
                min_z.saturating_sub(pad),
                max_z.saturating_add(pad),
            ))
        };

        let mut map = Self {
            name: raw.name,
            island: raw.island,
            spawn_cove: raw.spawn_cove,
            player_spawn: raw.player_spawn,
            stream: raw.stream,
            wreck: raw.wreck,
            flotsam_spots: raw.flotsam_spots,
            npcs: raw.npcs,
            stream_segments,
            stream_bbox,
            content_hash_cached: 0,
        };
        map.content_hash_cached = map.compute_content_hash();
        map
    }

    /// Validate all island layout parameters and bounds.
    pub fn validate(&self) -> Result<(), String> {
        if self.name.trim().is_empty() {
            return Err("name: must be non-empty".into());
        }

        let isl = &self.island;
        if isl.coast_warp_coarse == 0 || isl.coast_warp_fine == 0 {
            return Err("island: coast_warp_coarse and coast_warp_fine must be > 0".into());
        }
        if isl.mountain_radius <= 0
            || isl.jungle_radius <= isl.mountain_radius
            || isl.palm_grove_radius <= isl.jungle_radius
            || isl.beach_inner_radius <= isl.palm_grove_radius
            || isl.beach_radius < isl.beach_inner_radius
            || isl.lagoon_radius <= isl.beach_radius
            || isl.reef_radius <= isl.lagoon_radius
        {
            return Err(
                "island: radii must be strictly increasing (0 < mountain < jungle < palm_grove < beach_inner <= beach < lagoon < reef)"
                    .into(),
            );
        }
        if isl.mountain_base_offset < 0
            || isl.mountain_peak_rise < 0
            || isl.mountain_max_offset < isl.mountain_base_offset
            || i32::from(SEA_LEVEL) + isl.mountain_max_offset >= CHUNK_HEIGHT as i32
        {
            return Err("island: mountain offsets out of chunk height bounds".into());
        }
        if isl.jungle_base_offset < 0
            || isl.jungle_rise < 0
            || isl.jungle_max_offset < isl.jungle_base_offset
            || i32::from(SEA_LEVEL) + isl.jungle_max_offset >= CHUNK_HEIGHT as i32
        {
            return Err("island: jungle offsets out of chunk height bounds".into());
        }

        let c = &self.spawn_cove;
        if c.x_min > c.x_max || c.z_min > c.z_max {
            return Err("spawn_cove: x_min <= x_max and z_min <= z_max required".into());
        }
        if c.lagoon_edge_x_min > c.lagoon_edge_x_max {
            return Err("spawn_cove: lagoon_edge_x_min <= lagoon_edge_x_max required".into());
        }
        if c.tree_clear_x_min > c.tree_clear_x_max || c.tree_clear_z_min > c.tree_clear_z_max {
            return Err("spawn_cove: tree_clear bounds must be ordered".into());
        }
        if !c.native_safe_x[0].is_finite()
            || !c.native_safe_x[1].is_finite()
            || c.native_safe_x[0] > c.native_safe_x[1]
            || !c.native_safe_z[0].is_finite()
            || !c.native_safe_z[1].is_finite()
            || c.native_safe_z[0] > c.native_safe_z[1]
        {
            return Err("spawn_cove: native_safe_x/z must be finite and ordered".into());
        }

        let ps = &self.player_spawn;
        if !ps.initial_yaw.is_finite() || ps.fallback_pos.iter().any(|v| !v.is_finite()) {
            return Err("player_spawn: initial_yaw and fallback_pos must be finite".into());
        }

        let s = &self.stream;
        if s.waypoints.len() == 1 {
            return Err("stream.waypoints: must be empty or have at least 2 points".into());
        }
        if s.bed_radius_sq < 0
            || s.bank_radius_sq < 0
            || s.flow_radius_sq < 0
            || s.clearance_radius_sq < 0
        {
            return Err("stream: radius_sq values must be >= 0".into());
        }

        if let Some(w) = &self.wreck {
            if w.footprint_x[0] > w.footprint_x[1] || w.footprint_z[0] > w.footprint_z[1] {
                return Err("wreck: footprint bounds must be ordered".into());
            }
            if w.origin[1] < 0 || w.origin[1] + 15 >= CHUNK_HEIGHT as i32 {
                return Err("wreck.origin[1]: out of chunk height bounds".into());
            }
            for (i, p) in w.chests.iter().enumerate() {
                if p[1] < 0 || p[1] >= CHUNK_HEIGHT as i32 {
                    return Err(format!("wreck.chests[{i}]: y out of bounds"));
                }
            }
            if let Some(l) = w.lantern
                && (l[1] < 0 || l[1] >= CHUNK_HEIGHT as i32)
            {
                return Err("wreck.lantern: y out of bounds".into());
            }
            for (i, p) in w.cannons.iter().enumerate() {
                if p[1] < 0 || p[1] >= CHUNK_HEIGHT as i32 {
                    return Err(format!("wreck.cannons[{i}]: y out of bounds"));
                }
            }
        }

        for (i, p) in self.flotsam_spots.iter().enumerate() {
            if p[1] < 0 || p[1] >= CHUNK_HEIGHT as i32 {
                return Err(format!("flotsam_spots[{i}]: y out of bounds"));
            }
        }

        let mut seen_slots = std::collections::BTreeSet::new();
        for (i, npc) in self.npcs.iter().enumerate() {
            if !seen_slots.insert(npc.slot) {
                return Err(format!("npcs[{i}]: duplicate slot {}", npc.slot));
            }
            if !npc.x.is_finite()
                || !npc.z.is_finite()
                || !npc.radius.is_finite()
                || npc.radius < 0.0
                || !npc.max_hp.is_finite()
                || npc.max_hp <= 0.0
            {
                return Err(format!("npcs[{i}]: invalid coordinates, radius, or max_hp"));
            }
        }

        Ok(())
    }

    /// Deterministic FNV-1a 64-bit hash over canonical preset data + `GENERATOR_VERSION`.
    #[inline]
    #[must_use]
    pub fn content_hash(&self) -> u64 {
        self.content_hash_cached
    }

    fn compute_content_hash(&self) -> u64 {
        let mut h = Fnv1a64::new();
        let wi = |h: &mut Fnv1a64, v: i32| h.write_u32(v as u32);
        let ws = |h: &mut Fnv1a64, s: &str| {
            h.write_u32(s.len() as u32);
            h.write_bytes(s.as_bytes());
        };
        h.write_u32(GENERATOR_VERSION);
        ws(&mut h, &self.name);

        let isl = &self.island;
        wi(&mut h, isl.center[0]);
        wi(&mut h, isl.center[1]);
        h.write_u64(isl.coast_warp_coarse);
        h.write_u64(isl.coast_warp_fine);
        wi(&mut h, isl.mountain_radius);
        wi(&mut h, isl.mountain_base_offset);
        wi(&mut h, isl.mountain_peak_rise);
        wi(&mut h, isl.mountain_max_offset);
        wi(&mut h, isl.jungle_radius);
        wi(&mut h, isl.jungle_base_offset);
        wi(&mut h, isl.jungle_rise);
        wi(&mut h, isl.jungle_max_offset);
        wi(&mut h, isl.palm_grove_radius);
        wi(&mut h, isl.beach_inner_radius);
        wi(&mut h, isl.beach_radius);
        wi(&mut h, isl.lagoon_radius);
        wi(&mut h, isl.reef_radius);

        let c = &self.spawn_cove;
        wi(&mut h, c.x_min);
        wi(&mut h, c.x_max);
        wi(&mut h, c.z_min);
        wi(&mut h, c.z_max);
        wi(&mut h, c.shore_z);
        wi(&mut h, c.lagoon_edge_x_min);
        wi(&mut h, c.lagoon_edge_x_max);
        wi(&mut h, c.lagoon_edge_z);
        wi(&mut h, c.tree_clear_x_min);
        wi(&mut h, c.tree_clear_x_max);
        wi(&mut h, c.tree_clear_z_min);
        wi(&mut h, c.tree_clear_z_max);
        h.write_f32(c.native_safe_x[0]);
        h.write_f32(c.native_safe_x[1]);
        h.write_f32(c.native_safe_z[0]);
        h.write_f32(c.native_safe_z[1]);

        let ps = &self.player_spawn;
        wi(&mut h, ps.origin[0]);
        wi(&mut h, ps.origin[1]);
        wi(&mut h, ps.slot_step[0]);
        wi(&mut h, ps.slot_step[1]);
        h.write_f32(ps.initial_yaw);
        h.write_f32(ps.fallback_pos[0]);
        h.write_f32(ps.fallback_pos[1]);
        h.write_f32(ps.fallback_pos[2]);

        h.write_u32(self.stream.waypoints.len() as u32);
        for &[wx, wz] in &self.stream.waypoints {
            wi(&mut h, wx);
            wi(&mut h, wz);
        }
        h.write_u64(self.stream.bed_radius_sq as u64);
        h.write_u64(self.stream.bank_radius_sq as u64);
        h.write_u64(self.stream.flow_radius_sq as u64);
        h.write_u64(self.stream.clearance_radius_sq as u64);

        match &self.wreck {
            None => h.write_u8(0),
            Some(w) => {
                h.write_u8(1);
                wi(&mut h, w.footprint_x[0]);
                wi(&mut h, w.footprint_x[1]);
                wi(&mut h, w.footprint_z[0]);
                wi(&mut h, w.footprint_z[1]);
                wi(&mut h, w.step1_max[0]);
                wi(&mut h, w.step1_max[1]);
                wi(&mut h, w.step2_max[0]);
                wi(&mut h, w.step2_max[1]);
                wi(&mut h, w.origin[0]);
                wi(&mut h, w.origin[1]);
                wi(&mut h, w.origin[2]);
                h.write_u32(w.chests.len() as u32);
                for &[x, y, z] in &w.chests {
                    wi(&mut h, x);
                    wi(&mut h, y);
                    wi(&mut h, z);
                }
                match w.lantern {
                    None => h.write_u8(0),
                    Some([x, y, z]) => {
                        h.write_u8(1);
                        wi(&mut h, x);
                        wi(&mut h, y);
                        wi(&mut h, z);
                    }
                }
                h.write_u32(w.cannons.len() as u32);
                for &[x, y, z] in &w.cannons {
                    wi(&mut h, x);
                    wi(&mut h, y);
                    wi(&mut h, z);
                }
            }
        }

        h.write_u32(self.flotsam_spots.len() as u32);
        for &[x, y, z] in &self.flotsam_spots {
            wi(&mut h, x);
            wi(&mut h, y);
            wi(&mut h, z);
        }

        h.write_u32(self.npcs.len() as u32);
        for npc in &self.npcs {
            h.write_u32(u32::from(npc.slot));
            h.write_u8(npc.kind);
            h.write_u8(npc.team);
            h.write_f32(npc.x);
            h.write_f32(npc.z);
            h.write_f32(npc.radius);
            h.write_f32(npc.max_hp);
            h.write_u8(npc.min_tier);
            h.write_u8(npc.weapon);
        }

        h.finish()
    }

    /// True inside the flat white-sand spawn beach cove.
    #[inline]
    #[must_use]
    pub fn is_spawn_beach_cove(&self, wx: i32, wz: i32) -> bool {
        let c = &self.spawn_cove;
        wx >= c.x_min && wx <= c.x_max && wz >= c.z_min && wz <= c.z_max
    }

    /// True inside the tree-free clearing around the spawn cove.
    #[inline]
    #[must_use]
    pub fn is_spawn_tree_clear(&self, wx: i32, wz: i32) -> bool {
        let c = &self.spawn_cove;
        wx >= c.tree_clear_x_min
            && wx <= c.tree_clear_x_max
            && wz >= c.tree_clear_z_min
            && wz <= c.tree_clear_z_max
    }

    /// True inside the safe-zone box where hostile natives will not pursue.
    #[inline]
    #[must_use]
    pub fn is_native_safe_zone(&self, x: f32, z: f32) -> bool {
        let c = &self.spawn_cove;
        x >= c.native_safe_x[0]
            && x <= c.native_safe_x[1]
            && z >= c.native_safe_z[0]
            && z <= c.native_safe_z[1]
    }

    /// True inside the beached shipwreck's shallow-sandbar footprint.
    #[inline]
    #[must_use]
    pub fn is_wreck_footprint(&self, wx: i32, wz: i32) -> bool {
        let Some(w) = &self.wreck else {
            return false;
        };
        wx >= w.footprint_x[0]
            && wx <= w.footprint_x[1]
            && wz >= w.footprint_z[0]
            && wz <= w.footprint_z[1]
    }

    /// Minimum squared distance (in blocks²) from `(wx, wz)` to the stream polyline.
    #[inline]
    #[must_use]
    pub fn stream_dist_sq(&self, wx: i32, wz: i32) -> i64 {
        let Some((min_x, max_x, min_z, max_z)) = self.stream_bbox else {
            return i64::MAX;
        };
        if wx < min_x || wx > max_x || wz < min_z || wz > max_z {
            return i64::MAX;
        }
        let px = i64::from(wx);
        let pz = i64::from(wz);
        let mut best = i64::MAX;
        for seg in &self.stream_segments {
            let (cx, cz) = if seg.len2 == 0 {
                (seg.ax, seg.az)
            } else {
                let num = ((px - seg.ax) * seg.vx + (pz - seg.az) * seg.vz).clamp(0, seg.len2);
                (
                    seg.ax + (seg.vx * num) / seg.len2,
                    seg.az + (seg.vz * num) / seg.len2,
                )
            };
            let d2 = (px - cx) * (px - cx) + (pz - cz) * (pz - cz);
            if d2 < best {
                best = d2;
            }
        }
        best
    }

    /// Downstream unit horizontal flow direction `(dx, dz)` when `(wx, wz)` is
    /// in or immediately adjacent to the freshwater stream.
    #[inline]
    #[must_use]
    pub fn stream_flow_dir(&self, wx: i32, wz: i32) -> Option<(f32, f32)> {
        let (min_x, max_x, min_z, max_z) = self.stream_bbox?;
        if wx < min_x || wx > max_x || wz < min_z || wz > max_z {
            return None;
        }
        let px = i64::from(wx);
        let pz = i64::from(wz);
        let mut best_d2 = i64::MAX;
        let mut best_dir = (0.0f32, 0.0f32);
        for seg in &self.stream_segments {
            let (cx, cz) = if seg.len2 == 0 {
                (seg.ax, seg.az)
            } else {
                let num = ((px - seg.ax) * seg.vx + (pz - seg.az) * seg.vz).clamp(0, seg.len2);
                (
                    seg.ax + (seg.vx * num) / seg.len2,
                    seg.az + (seg.vz * num) / seg.len2,
                )
            };
            let d2 = (px - cx) * (px - cx) + (pz - cz) * (pz - cz);
            if d2 < best_d2 {
                best_d2 = d2;
                best_dir = (seg.dir_x, seg.dir_z);
            }
        }
        (best_d2 <= self.stream.flow_radius_sq).then_some(best_dir)
    }

    /// Built-in `maps/new-nassau.toml` fixture for tests and benchmarks only.
    #[cfg(any(test, feature = "test-support"))]
    #[must_use]
    pub fn test_fixture() -> std::sync::Arc<Self> {
        static FIXTURE: std::sync::OnceLock<std::sync::Arc<SurvivalMap>> =
            std::sync::OnceLock::new();
        std::sync::Arc::clone(FIXTURE.get_or_init(|| {
            std::sync::Arc::new(
                Self::from_toml(include_str!("../../../maps/new-nassau.toml"))
                    .expect("maps/new-nassau.toml must be valid"),
            )
        }))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn new_nassau_fixture_parses_and_hash_is_stable() {
        let map = SurvivalMap::test_fixture();
        assert_eq!(map.name, "new-nassau");
        assert_eq!(map.island.center, [-46, -46]);
        assert_eq!(map.npcs.len(), 17);
        assert!(map.wreck.is_some());
        assert_ne!(map.content_hash(), 0);
        // Re-parsing produces identical hash.
        let again = SurvivalMap::from_toml(include_str!("../../../maps/new-nassau.toml")).unwrap();
        assert_eq!(map.content_hash(), again.content_hash());
    }

    #[test]
    fn validate_rejects_bad_radii_and_duplicate_npc_slots() {
        let src = include_str!("../../../maps/new-nassau.toml");
        let bad_radii = src.replace("jungle_radius = 48", "jungle_radius = 20");
        assert!(
            SurvivalMap::from_toml(&bad_radii)
                .unwrap_err()
                .contains("radii")
        );

        let dup_slot = src.replace("slot = 1\nkind = 1", "slot = 0\nkind = 1");
        assert!(
            SurvivalMap::from_toml(&dup_slot)
                .unwrap_err()
                .contains("duplicate slot")
        );
    }
}
