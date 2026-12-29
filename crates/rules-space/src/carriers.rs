//! Default `carriers` map: two capital-ship hulls (sphere chains) replace the legacy
//! stations, beacons and gates; the 16 legacy asteroids are kept.
//!
//! Layout is expressed in Unreal world metres and converted to server axes
//! `(ueY, ueZ, -ueX)`. Local carrier frame: `+X` bow, yaw as in Unreal.

use glam::Vec3;

use crate::{Obstacle, default_arena_obstacles};

pub const CARRIERS_MAP: &str = "carriers";

const fn fnv1a64(bytes: &[u8]) -> u64 {
    let mut hash = 0xcbf2_9ce4_8422_2325_u64;
    let mut i = 0;
    while i < bytes.len() {
        hash = (hash ^ bytes[i] as u64).wrapping_mul(0x0000_0100_0000_01b3);
        i += 1;
    }
    hash
}

/// Stable non-zero identity announced in `Welcome.map_hash`; bump the version on layout changes.
pub const CARRIERS_MAP_HASH: u64 = fnv1a64(b"popgun-space/carriers/v2");

/// True when a client `Welcome` announces the carriers layout.
pub fn is_carriers_map(map_name: &str, map_hash: u64) -> bool {
    map_hash == CARRIERS_MAP_HASH && map_name == CARRIERS_MAP
}

const AURORA_ORIGIN: [f32; 3] = [-950.0, 0.0, -450.0];
const BASTION_ORIGIN: [f32; 3] = [1120.0, 160.0, 480.0];
// Bastion yaw is -72 degrees; constants keep the layout free of platform libm differences.
const BASTION_COS: f32 = 0.309_017;
const BASTION_SIN: f32 = -0.951_056_5;

const CHAIN_X_MAX: i32 = 1200;
const CHAIN_STEP: usize = 150;
const AURORA_ROWS_Y: [f32; 3] = [-150.0, 0.0, 150.0];
// (local z, radius). 107 > 150/sqrt(2) closes the vertical gaps between grid rows and columns.
const AURORA_SPHERE: (f32, f32) = (-48.0, 107.0);
const BASTION_SPHERE: (f32, f32) = (0.0, 125.0);
// End caps on the centreline as (local x, radius); each sphere's tip lands on the hull tip.
const AURORA_CAPS: [(f32, f32); 2] = [(-1250.0, 100.0), (1300.0, 100.0)];
const BASTION_CAPS: [(f32, f32); 2] = [(-1255.0, 125.0), (1275.0, 125.0)];

const ASTEROID_MIN_RADIUS: f32 = 10.0;

fn ue_to_server(ue: [f32; 3]) -> Vec3 {
    Vec3::new(ue[1], ue[2], -ue[0])
}

fn aurora_to_server(local: [f32; 3]) -> Vec3 {
    ue_to_server([
        AURORA_ORIGIN[0] + local[0],
        AURORA_ORIGIN[1] + local[1],
        AURORA_ORIGIN[2] + local[2],
    ])
}

fn bastion_to_server(local: [f32; 3]) -> Vec3 {
    ue_to_server([
        BASTION_ORIGIN[0] + local[0] * BASTION_COS - local[1] * BASTION_SIN,
        BASTION_ORIGIN[1] + local[0] * BASTION_SIN + local[1] * BASTION_COS,
        BASTION_ORIGIN[2] + local[2],
    ])
}

fn hull_sphere(center: Vec3, radius: f32) -> Obstacle {
    Obstacle {
        center: center.to_array(),
        radius,
        is_station: true,
    }
}

/// 16 legacy asteroids, then Aurora (51 grid + 2 caps) and Bastion (17 chain + 2 caps) hull spheres.
pub fn carriers_obstacles() -> Vec<Obstacle> {
    let mut obstacles: Vec<Obstacle> = default_arena_obstacles()
        .into_iter()
        .filter(|o| !o.is_station && o.radius > ASTEROID_MIN_RADIUS)
        .collect();
    for x in (-CHAIN_X_MAX..=CHAIN_X_MAX).step_by(CHAIN_STEP) {
        for y in AURORA_ROWS_Y {
            let center = aurora_to_server([x as f32, y, AURORA_SPHERE.0]);
            obstacles.push(hull_sphere(center, AURORA_SPHERE.1));
        }
    }
    for (x, radius) in AURORA_CAPS {
        obstacles.push(hull_sphere(
            aurora_to_server([x, 0.0, AURORA_SPHERE.0]),
            radius,
        ));
    }
    for x in (-CHAIN_X_MAX..=CHAIN_X_MAX).step_by(CHAIN_STEP) {
        let center = bastion_to_server([x as f32, 0.0, BASTION_SPHERE.0]);
        obstacles.push(hull_sphere(center, BASTION_SPHERE.1));
    }
    for (x, radius) in BASTION_CAPS {
        obstacles.push(hull_sphere(
            bastion_to_server([x, 0.0, BASTION_SPHERE.0]),
            radius,
        ));
    }
    obstacles
}

/// Human spawn above the Aurora dock, heading Unreal `+X`; distinct per player id.
pub fn human_spawn(player: u32) -> Vec3 {
    let col = (player % 8) as f32;
    let row = ((player / 8) % 8) as f32;
    let layer = ((player / 64) % 4) as f32;
    aurora_to_server([
        150.0 - 35.0 * row,
        -100.0 + 25.0 * col,
        110.0 + 15.0 * layer,
    ])
}

/// Bot spawn leaving the Bastion near-side hangar. Keyed by the server-unique player id,
/// not the SDK slot (identical across clients), so concurrent bots never share a point and
/// a reconnecting player keeps its own.
pub fn bot_spawn(player: u32) -> Vec3 {
    let i = player;
    let m = i % 13;
    let k = if m == 0 {
        0
    } else if m % 2 == 1 {
        (m as i32 + 1) / 2
    } else {
        -(m as i32 / 2)
    };
    let row = ((i / 13) % 3) as f32;
    let layer = ((i / 39) % 4) as f32;
    bastion_to_server([
        140.0 + 40.0 * k as f32,
        -175.0 - 30.0 * row,
        -15.0 + 30.0 * layer,
    ])
}

/// Unit direction (server axes) from a Bastion bot spawn out of the near-side hangar
/// (carrier local -Y), away from the hull; SDK bots start their flight along it.
pub fn bot_launch_direction() -> [f32; 3] {
    (bastion_to_server([0.0, -1.0, 0.0]) - bastion_to_server([0.0; 3]))
        .normalize()
        .to_array()
}

/// Digits only, at least `min_len` long, and zero-padded only up to `min_len` (as `{:0min_len}` prints).
fn canonical_number(digits: &str, min_len: usize) -> Option<u32> {
    let padded_too_far = digits.len() > min_len && digits.starts_with('0');
    if digits.len() < min_len || padded_too_far || !digits.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    digits.parse().ok().filter(|&n| n >= 1)
}

/// Strict parse of the SDK bot name `BOT-{slot:02}-{serial}` into `(slot, serial)`.
pub fn parse_sdk_bot_name(name: &str) -> Option<(u32, u32)> {
    let (slot, serial) = name.strip_prefix("BOT-")?.split_once('-')?;
    Some((canonical_number(slot, 2)?, canonical_number(serial, 1)?))
}

/// Spawn point for a joining player; SDK bots and humans use different carriers.
pub fn spawn_for(player: u32, name: &str) -> Vec3 {
    match parse_sdk_bot_name(name) {
        Some(_) => bot_spawn(player),
        None => human_spawn(player),
    }
}

impl crate::SpaceConfig {
    /// Config for the default `carriers` map: hull and asteroid obstacles plus carrier spawn roles.
    pub fn carriers() -> Self {
        Self {
            obstacles: carriers_obstacles(),
            carriers_spawns: true,
            ..Self::default()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const SHIP_RADIUS: f32 = 4.0;

    fn clearance(p: Vec3, obstacles: &[Obstacle]) -> f32 {
        obstacles
            .iter()
            .map(|o| p.distance(Vec3::from(o.center)) - o.radius - SHIP_RADIUS)
            .fold(f32::INFINITY, f32::min)
    }

    #[test]
    fn obstacles_keep_16_asteroids_and_replace_legacy_structures() {
        let obstacles = carriers_obstacles();
        let legacy = default_arena_obstacles();
        let asteroids: Vec<_> = legacy
            .iter()
            .filter(|o| !o.is_station && o.radius > ASTEROID_MIN_RADIUS)
            .collect();
        assert_eq!(asteroids.len(), 16);
        assert_eq!(obstacles.len(), 16 + 51 + 2 + 17 + 2);
        assert!(asteroids.iter().all(|a| obstacles.contains(a)));
        assert!(
            obstacles
                .iter()
                .filter(|o| !o.is_station)
                .all(|o| o.radius > ASTEROID_MIN_RADIUS)
        );
        assert!(
            legacy
                .iter()
                .filter(|o| o.is_station)
                .all(|o| !obstacles.contains(o))
        );
    }

    #[test]
    fn hull_spheres_match_contract_transform() {
        let obstacles = carriers_obstacles();
        let near = |c: Vec3, r: f32| {
            obstacles
                .iter()
                .any(|o| Vec3::from(o.center).distance(c) < 0.01 && o.radius == r)
        };
        // Aurora local (0,0,-48) -> UE (-950,0,-498) -> server (0,-498,950).
        assert!(near(Vec3::new(0.0, -498.0, 950.0), 107.0));
        // Aurora local (1200,150,-48) -> UE (250,150,-498) -> server (150,-498,-250).
        assert!(near(Vec3::new(150.0, -498.0, -250.0), 107.0));
        // Aurora bow cap local (1300,0,-48) -> UE (350,0,-498); stern cap (-1250,0,-48) -> UE (-2200,0,-498).
        assert!(near(Vec3::new(0.0, -498.0, -350.0), 100.0));
        assert!(near(Vec3::new(0.0, -498.0, 2200.0), 100.0));
        // Bastion local (0,0,0) -> UE (1120,160,480) -> server (160,480,-1120).
        assert!(near(Vec3::new(160.0, 480.0, -1120.0), 125.0));
        // Bastion local (1200,0,0), yaw -72 -> UE (1490.8,-981.3,480).
        let at = |x: f32| Vec3::new(160.0 - x * 0.951_056_5, 480.0, -1120.0 - x * 0.309_017);
        assert!(near(at(1200.0), 125.0));
        assert!(near(at(1275.0), 125.0));
        assert!(near(at(-1255.0), 125.0));
    }

    #[test]
    fn welcome_identity_is_stable_and_non_zero() {
        // Pinned from the built constant and cross-checked with an independent FNV-1a 64.
        assert_eq!(CARRIERS_MAP_HASH, 0xcbdf_0fd9_48f4_cf18);
        assert_ne!(CARRIERS_MAP_HASH, 0);
        assert!(is_carriers_map("carriers", CARRIERS_MAP_HASH));
        assert!(!is_carriers_map("carriers", 0));
        assert!(!is_carriers_map("empty", CARRIERS_MAP_HASH));
    }

    #[test]
    fn sdk_bot_name_parse_is_strict() {
        assert_eq!(parse_sdk_bot_name("BOT-01-1"), Some((1, 1)));
        assert_eq!(parse_sdk_bot_name("BOT-24-4000000"), Some((24, 4_000_000)));
        assert_eq!(parse_sdk_bot_name("BOT-100-9"), Some((100, 9)));
        for human in [
            "BOT-1-2",
            "BOT-00-1",
            "BOT-001-1",
            "BOT-01-0",
            "BOT-01-05",
            "BOT-01-",
            "BOT--1",
            "BOT-+1-2",
            "BOT-01-2 ",
            " BOT-01-2",
            "bot-01-2",
            "BOT-01-2-3",
            "BOT-0a-2",
            "BOT-01-99999999999",
            "Pilot",
            "",
        ] {
            assert_eq!(parse_sdk_bot_name(human), None, "{human:?}");
        }
    }

    #[test]
    fn spawns_are_distinct_clear_of_obstacles_and_inside_bounds() {
        let obstacles = carriers_obstacles();
        let arena = crate::SpaceConfig::default().arena_radius;
        let mut seen = Vec::new();
        for n in 0..256 {
            let p = human_spawn(n);
            // Humans stay >= 100 m above the Aurora local origin plane, over the open dock.
            assert!(p.y >= -450.0 + 110.0 - 0.01, "{n}");
            assert!(clearance(p, &obstacles) > 30.0, "human {n} {p}");
            assert!(p.length() < arena);
            seen.push(p);
        }
        for id in 0..156 {
            let p = bot_spawn(id);
            assert!(clearance(p, &obstacles) > 30.0, "bot {id} {p}");
            assert!(p.length() < arena);
            seen.push(p);
        }
        for (i, a) in seen.iter().enumerate() {
            assert!(
                seen[i + 1..].iter().all(|b| a.distance(*b) > 10.0),
                "duplicate spawn {a}"
            );
        }
        // Bastion first point per contract: UE (996.83,-27.23,465) -> server (-27.23,465,-996.83).
        assert!(bot_spawn(0).distance(Vec3::new(-27.23, 465.0, -996.83)) < 0.05);
        assert!(human_spawn(0).distance(Vec3::new(-100.0, -340.0, 800.0)) < 0.01);
    }

    #[test]
    fn hull_spheres_stay_in_bounds_and_off_asteroids() {
        let obstacles = carriers_obstacles();
        let (asteroids, hulls): (Vec<_>, Vec<_>) = obstacles.iter().partition(|o| !o.is_station);
        let arena = crate::SpaceConfig::default().arena_radius;
        for h in &hulls {
            let hc = Vec3::from(h.center);
            assert!(hc.length() + h.radius < arena, "{hc}");
            for a in &asteroids {
                let gap = hc.distance(Vec3::from(a.center)) - h.radius - a.radius;
                assert!(gap > 0.0, "hull {hc} overlaps asteroid {:?}", a.center);
            }
        }
    }

    #[test]
    fn aurora_grid_is_gapless_and_end_caps_reach_tips() {
        let obstacles = carriers_obstacles();
        // Aurora spheres all sit on the plane y = UE z -498 (server) around x=0.
        let aurora: Vec<_> = obstacles
            .iter()
            .filter(|o| o.is_station && o.center[1] == -498.0)
            .collect();
        assert_eq!(aurora.len(), 53);
        // Any vertical line through the grid footprint hits a sphere (checked on a 5 m lattice).
        let mut ux = -1200.0_f32;
        while ux <= 1200.0 {
            let mut uy = -150.0_f32;
            while uy <= 150.0 {
                let p = aurora_to_server([ux, uy, 0.0]);
                let blocked = aurora
                    .iter()
                    .any(|o| (p.x - o.center[0]).hypot(p.z - o.center[2]) < o.radius);
                assert!(blocked, "vertical gap at local ({ux},{uy})");
                uy += 5.0;
            }
            ux += 5.0;
        }
        // Tips: UE x 450 (bow) and -2300 (stern) are server z -450 and 2300.
        let bow = aurora
            .iter()
            .map(|o| o.center[2] - o.radius)
            .fold(f32::INFINITY, f32::min);
        let stern = aurora
            .iter()
            .map(|o| o.center[2] + o.radius)
            .fold(f32::NEG_INFINITY, f32::max);
        assert_eq!((bow, stern), (-450.0, 2300.0));
        // Deck: highest sphere top stays within 1.5 m of hull top z=58; launch plane z>=110 is clear.
        let top = aurora
            .iter()
            .map(|o| o.center[1] + o.radius)
            .fold(f32::NEG_INFINITY, f32::max);
        assert!((top - (-450.0 + 58.0)).abs() < 1.5, "{top}");
    }

    #[test]
    fn bot_launch_direction_leaves_the_hangar_clear_of_hulls() {
        let obstacles = carriers_obstacles();
        let dir = Vec3::from(bot_launch_direction());
        assert!((dir.length() - 1.0).abs() < 1e-4);
        for id in 0..39 {
            let start = bot_spawn(id);
            for step in 0..=60 {
                let p = start + dir * (step as f32 * 5.0);
                assert!(clearance(p, &obstacles) > 0.0, "bot {id} step {step}");
            }
        }
    }
}
