//! TOML map layout for `rules-moba` (`maps/*.toml`).

use glam::Vec2;
use serde::{Deserialize, Serialize};
use sim::Fnv1a64;

use crate::{MAX_NAV_EDGES, NavGraph};

pub const MAX_NAV_NODES: usize = 2048;

/// Pair of 2D XZ coordinates, one per team.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct TeamPair {
    pub team1: [f32; 2],
    pub team2: [f32; 2],
}

/// Static tower placement on a MOBA map.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct TowerSpawn {
    pub team: u8,
    pub lane: u8,
    pub position: [f32; 2],
}

/// Full MOBA map layout loaded from `maps/<name>.toml`.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct MobaMap {
    pub name: String,
    pub half_extent: f32,
    pub bases: TeamPair,
    pub cores: TeamPair,
    pub lane_corners: [[f32; 2]; 3],
    pub towers: Vec<TowerSpawn>,
    pub nav: NavGraph,
}

impl MobaMap {
    /// Parses and validates a MOBA map from TOML text.
    pub fn from_toml(src: &str) -> Result<Self, String> {
        let map: Self = toml::from_str(src).map_err(|e| format!("moba map TOML: {e}"))?;
        map.validate()?;
        Ok(map)
    }

    /// Validates map geometry, bounds, team/lane indices, and navigation graph invariants.
    pub fn validate(&self) -> Result<(), String> {
        if self.name.trim().is_empty() {
            return Err("name: must not be empty".to_owned());
        }
        if !self.half_extent.is_finite() || self.half_extent <= 0.0 {
            return Err(format!(
                "half_extent: must be finite and > 0 (got {})",
                self.half_extent
            ));
        }
        let lim = self.half_extent;
        check_point("bases.team1", self.bases.team1, lim)?;
        check_point("bases.team2", self.bases.team2, lim)?;
        check_point("cores.team1", self.cores.team1, lim)?;
        check_point("cores.team2", self.cores.team2, lim)?;
        for (i, &corner) in self.lane_corners.iter().enumerate() {
            check_point(&format!("lane_corners[{i}]"), corner, lim)?;
        }
        for (i, t) in self.towers.iter().enumerate() {
            if t.team != 1 && t.team != 2 {
                return Err(format!("towers[{i}].team: must be 1 or 2 (got {})", t.team));
            }
            if t.lane >= 3 {
                return Err(format!("towers[{i}].lane: must be < 3 (got {})", t.lane));
            }
            check_point(&format!("towers[{i}].position"), t.position, lim)?;
        }
        if self.nav.nodes.len() > MAX_NAV_NODES {
            return Err(format!(
                "nav.nodes: {} exceeds max {MAX_NAV_NODES}",
                self.nav.nodes.len()
            ));
        }
        if self.nav.edges.len() > MAX_NAV_EDGES {
            return Err(format!(
                "nav.edges: {} exceeds max {MAX_NAV_EDGES}",
                self.nav.edges.len()
            ));
        }
        for (i, &n) in self.nav.nodes.iter().enumerate() {
            check_point(&format!("nav.nodes[{i}]"), n, lim)?;
        }
        let node_count = self.nav.nodes.len();
        for (i, &(a, b)) in self.nav.edges.iter().enumerate() {
            if a >= node_count || b >= node_count {
                return Err(format!(
                    "nav.edges[{i}]: index ({a}, {b}) out of range (nodes = {node_count})"
                ));
            }
        }
        Ok(())
    }

    /// Deterministic 64-bit FNV-1a hash of the canonical map geometry and nav graph.
    #[must_use]
    pub fn content_hash(&self) -> u64 {
        let mut h = Fnv1a64::new();
        h.write_bytes(b"popgun-moba/map/v1");
        h.write_f32(self.half_extent);
        hash_pt(&mut h, self.bases.team1);
        hash_pt(&mut h, self.bases.team2);
        hash_pt(&mut h, self.cores.team1);
        hash_pt(&mut h, self.cores.team2);
        for &corner in &self.lane_corners {
            hash_pt(&mut h, corner);
        }
        h.write_u64(self.towers.len() as u64);
        for t in &self.towers {
            h.write_u8(t.team);
            h.write_u8(t.lane);
            hash_pt(&mut h, t.position);
        }
        h.write_u64(self.nav.nodes.len() as u64);
        for &n in &self.nav.nodes {
            hash_pt(&mut h, n);
        }
        h.write_u64(self.nav.edges.len() as u64);
        for &(a, b) in &self.nav.edges {
            h.write_u64(a as u64);
            h.write_u64(b as u64);
        }
        h.finish()
    }

    /// Team fountain/base position in XZ metres.
    #[must_use]
    pub fn base_pos(&self, team: u8) -> Vec2 {
        Vec2::from_array(if team == 1 {
            self.bases.team1
        } else {
            self.bases.team2
        })
    }

    /// Team core position in XZ metres.
    #[must_use]
    pub fn core_pos(&self, team: u8) -> Vec2 {
        Vec2::from_array(if team == 1 {
            self.cores.team1
        } else {
            self.cores.team2
        })
    }

    /// Midpoint / corner position for `lane` (`0` = top, `1` = mid, `2` = bot).
    #[must_use]
    pub fn lane_corner(&self, lane: u8) -> Vec2 {
        let idx = match lane {
            0 => 0,
            2 => 2,
            _ => 1,
        };
        Vec2::from_array(self.lane_corners[idx])
    }

    /// Minion lane waypoints for `team` advancing down `lane` toward the enemy core.
    #[must_use]
    pub fn lane_waypoints(&self, team: u8, lane: u8) -> Vec<Vec2> {
        let enemy = if team == 1 { 2 } else { 1 };
        vec![self.lane_corner(lane), self.core_pos(enemy)]
    }

    /// Built-in `maps/three-lane.toml` fixture for tests and benchmarks only.
    #[cfg(any(test, feature = "test-support"))]
    #[must_use]
    pub fn test_fixture() -> Self {
        Self::from_toml(include_str!("../../../maps/three-lane.toml"))
            .expect("maps/three-lane.toml must be valid")
    }
}

fn check_point(name: &str, p: [f32; 2], half_extent: f32) -> Result<(), String> {
    if !p[0].is_finite() || !p[1].is_finite() {
        return Err(format!("{name}: must be finite"));
    }
    if p[0].abs() > half_extent || p[1].abs() > half_extent {
        return Err(format!(
            "{name}: [{}, {}] exceeds half_extent {half_extent}",
            p[0], p[1]
        ));
    }
    Ok(())
}

fn hash_pt(h: &mut Fnv1a64, p: [f32; 2]) {
    h.write_f32(p[0]);
    h.write_f32(p[1]);
}

#[cfg(test)]
mod tests {
    use super::*;

    const THREE_LANE_GOLDEN_HASH: u64 = 0x6a11_34bf_10cd_a31b;

    #[test]
    fn three_lane_toml_matches_legacy_hardcodes_bitwise_and_golden_hash() {
        let map = MobaMap::test_fixture();
        assert_eq!(map.name, "three-lane");
        assert_eq!(map.half_extent.to_bits(), 60.0_f32.to_bits());

        assert_eq!(map.base_pos(1).x.to_bits(), (-50.0_f32).to_bits());
        assert_eq!(map.base_pos(1).y.to_bits(), (-50.0_f32).to_bits());
        assert_eq!(map.base_pos(2).x.to_bits(), 50.0_f32.to_bits());
        assert_eq!(map.base_pos(2).y.to_bits(), 50.0_f32.to_bits());

        assert_eq!(map.core_pos(1).x.to_bits(), (-46.0_f32).to_bits());
        assert_eq!(map.core_pos(1).y.to_bits(), (-46.0_f32).to_bits());
        assert_eq!(map.core_pos(2).x.to_bits(), 46.0_f32.to_bits());
        assert_eq!(map.core_pos(2).y.to_bits(), 46.0_f32.to_bits());

        let expected_corners = [[-50.0_f32, 50.0], [0.0, 0.0], [50.0, -50.0]];
        for (lane, corner) in expected_corners.iter().enumerate() {
            let got = map.lane_corner(lane as u8);
            assert_eq!(got.x.to_bits(), corner[0].to_bits());
            assert_eq!(got.y.to_bits(), corner[1].to_bits());
        }

        let expected_towers = [
            (1_u8, 0_u8, [-50.0_f32, 10.0]),
            (1_u8, 1_u8, [-20.0_f32, -20.0]),
            (1_u8, 2_u8, [10.0_f32, -50.0]),
            (2_u8, 0_u8, [-10.0_f32, 50.0]),
            (2_u8, 1_u8, [20.0_f32, 20.0]),
            (2_u8, 2_u8, [50.0_f32, -10.0]),
        ];
        assert_eq!(map.towers.len(), expected_towers.len());
        for (got, (team, lane, pos)) in map.towers.iter().zip(expected_towers) {
            assert_eq!(got.team, team);
            assert_eq!(got.lane, lane);
            assert_eq!(got.position[0].to_bits(), pos[0].to_bits());
            assert_eq!(got.position[1].to_bits(), pos[1].to_bits());
        }

        let expected_nodes = [
            [-50.0_f32, -50.0],
            [-50.0, 50.0],
            [0.0, 0.0],
            [50.0, -50.0],
            [50.0, 50.0],
        ];
        assert_eq!(map.nav.nodes.len(), expected_nodes.len());
        for (a, b) in map.nav.nodes.iter().zip(expected_nodes.iter()) {
            assert_eq!(a[0].to_bits(), b[0].to_bits());
            assert_eq!(a[1].to_bits(), b[1].to_bits());
        }
        assert_eq!(
            map.nav.edges,
            vec![
                (0, 1),
                (1, 4),
                (0, 2),
                (2, 4),
                (0, 3),
                (3, 4),
                (1, 2),
                (2, 3),
            ]
        );

        assert_eq!(map.content_hash(), THREE_LANE_GOLDEN_HASH);
    }

    #[test]
    fn validate_rejects_bad_nav_and_out_of_bounds() {
        let mut bad_edge = MobaMap::test_fixture();
        bad_edge.nav.edges.push((0, bad_edge.nav.nodes.len()));
        assert!(bad_edge.validate().unwrap_err().contains("nav.edges"));

        let mut too_many_edges = MobaMap::test_fixture();
        too_many_edges.nav.edges = vec![(0, 1); MAX_NAV_EDGES + 1];
        assert!(too_many_edges.validate().unwrap_err().contains("nav.edges"));

        let mut oob_tower = MobaMap::test_fixture();
        oob_tower.towers[0].position = [99.0, 0.0];
        assert!(oob_tower.validate().unwrap_err().contains("towers[0]"));

        let mut bad_team = MobaMap::test_fixture();
        bad_team.towers[0].team = 3;
        assert!(bad_team.validate().unwrap_err().contains("team"));
    }
}
