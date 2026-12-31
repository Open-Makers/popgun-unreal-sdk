//! Default `carriers` map: two capital-ship hulls replace the legacy stations, beacons and gates;
//! the 16 legacy asteroids are kept. Hulls keep a coarse sphere chain (laser occlusion and bot
//! avoidance) and an exact local-space box set that authoritative flight collides with.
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
pub const CARRIERS_MAP_HASH: u64 = fnv1a64(b"popgun-space/carriers/v7");

/// True when a client `Welcome` announces the carriers layout.
pub fn is_carriers_map(map_name: &str, map_hash: u64) -> bool {
    map_hash == CARRIERS_MAP_HASH && map_name == CARRIERS_MAP
}

const AURORA_ORIGIN: [f32; 3] = [-3555.0, -200.0, -1620.0];
const BASTION_ORIGIN: [f32; 3] = [3725.0, 360.0, 1650.0];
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

pub fn aurora_to_server(local: [f32; 3]) -> Vec3 {
    ue_to_server([
        AURORA_ORIGIN[0] + local[0],
        AURORA_ORIGIN[1] + local[1],
        AURORA_ORIGIN[2] + local[2],
    ])
}

pub fn bastion_to_server(local: [f32; 3]) -> Vec3 {
    ue_to_server([
        BASTION_ORIGIN[0] + local[0] * BASTION_COS - local[1] * BASTION_SIN,
        BASTION_ORIGIN[1] + local[0] * BASTION_SIN + local[1] * BASTION_COS,
        BASTION_ORIGIN[2] + local[2],
    ])
}

/// Server-space X coordinate past the Aurora lateral hangar mouths (`local -Y = -350 m`).
pub fn aurora_hangar_clear_x() -> f32 {
    aurora_to_server([0.0, -350.0, 0.0]).x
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

/// Human spawn interleaved across Aurora's two lateral `-Y` hangar bays (`slot & 1` selects
/// Bay 01 vs Bay 02), heading Unreal `-Y` (server `-X`) out of the open mouths; distinct per
/// player id (256 points, 128 per bay).
pub fn human_spawn(player: u32) -> Vec3 {
    let bay = (player & 1) as usize;
    let local = player >> 1;
    let col = local % 16;
    let row = (local / 16) % 4;
    let layer = (local / 64) % 2;
    let signed_col = if col.is_multiple_of(2) {
        (col / 2) as i32
    } else {
        -((col / 2 + 1) as i32)
    };
    let (xa, xb) = AURORA_HANGAR_BAYS_X[bay];
    let x_center = ((xa + xb) * 0.5) as f32;
    aurora_to_server([
        x_center + 12.0 * signed_col as f32,
        -244.0 + 16.0 * row as f32,
        -27.0 + 16.0 * layer as f32,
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

// ---------------------------------------------------------------------------------------------
// Hull collision boxes. All values are carrier-local Unreal metres (+X bow, Blender Y negated),
// quantised to 1/16 m so they are exact in f32/f64 and can be mirrored verbatim by any client.
// ---------------------------------------------------------------------------------------------

/// `[xmin, ymin, zmin, xmax, ymax, zmax]` in carrier-local Unreal metres.
pub type LocalBox = [f32; 6];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Hull {
    Aurora,
    Bastion,
}

/// Longest hull segment along the bow axis.
const SEGMENT_MAX_LEN: f64 = 150.0;
/// Largest width/height change between neighbouring segments (bounds the seam step).
const SEGMENT_MAX_STEP: f64 = 5.0;
/// A contact whose lateral penetration is below this reads as a graze, not a head-on hit.
/// Kept below the ship radius so a ship centred over a box seam still gets the entry normal.
pub const GRAZE_DEPTH: f32 = 3.0;
/// Extra clearance after an ejection from inside a box.
const SEPARATION_MARGIN: f32 = 0.05;
const MAX_SEPARATION_PASSES: usize = 8;
const SPINE_HALF_WIDTH: f64 = 40.0;
const SPINE_HEIGHT: f64 = 6.0;
const SPINE_X: (f64, f64) = (-1250.0, 960.0);
const AURORA_RECESSES: [(f64, f64); 4] = [
    (760.0, 900.0),
    (-60.0, 140.0),
    (-620.0, -480.0),
    (-1180.0, -1040.0),
];
const AURORA_RECESS_DEPTH: f64 = 34.0;
const BASTION_BAY_X: (f64, f64) = (-120.0, 400.0);
const BASTION_BAY_DEPTH: f64 = 95.0;
/// Authored Aurora twin lateral `-Y` hangar cuts (UE local metres):
/// Bay 01 `x[-590, -340]`, Bay 02 `x[-920, -670]` with an 80 m solid divider `x[-670, -590]`.
const AURORA_HANGAR_BAYS_X: [(f64, f64); 2] = [(-590.0, -340.0), (-920.0, -670.0)];
const AURORA_HANGAR_Y: (f64, f64) = (-350.0, -170.0);
const AURORA_HANGAR_Z: (f64, f64) = (-50.0, 12.0);

struct Profile {
    /// `[x, half_width, top_height, bottom_height, centre_z]`, ascending `x`.
    stations: Vec<[f64; 5]>,
    /// Shoulder height as a fraction of `top_height`.
    shoulder: f64,
    chamfer_drop: f64,
    chamfer_half_width: f64,
    deck_half_width: f64,
}

impl Profile {
    fn at(&self, x: f64) -> [f64; 4] {
        let first = self.stations[0];
        let last = self.stations[self.stations.len() - 1];
        if x <= first[0] {
            return [first[1], first[2], first[3], first[4]];
        }
        for pair in self.stations.windows(2) {
            let (a, b) = (pair[0], pair[1]);
            if x <= b[0] {
                let t = (x - a[0]) / (b[0] - a[0]);
                return std::array::from_fn(|i| a[i + 1] + (b[i + 1] - a[i + 1]) * t);
            }
        }
        [last[1], last[2], last[3], last[4]]
    }

    fn deck_z(&self, x: f64) -> f64 {
        let s = self.at(x);
        s[3] + s[1]
    }

    /// Keel, flank (up to the shoulder), chamfer and deck slabs as `(z0, z1, half_width)`.
    fn slabs(&self, s: [f64; 4]) -> [(f64, f64, f64); 4] {
        let [w, ht, hb, zc] = s;
        let shoulder = zc + ht * self.shoulder;
        let chamfer_top = zc + ht - self.chamfer_drop;
        [
            (zc - hb, zc - 0.38 * hb, 0.80 * w),
            (zc - 0.38 * hb, shoulder, 0.99 * w),
            (shoulder, chamfer_top, self.chamfer_half_width * w),
            (chamfer_top, zc + ht, self.deck_half_width * w),
        ]
    }

    fn edges(&self, forced: &[f64]) -> Vec<f64> {
        let first = self.stations[0][0];
        let last = self.stations[self.stations.len() - 1][0];
        let mut keys: Vec<f64> = self.stations.iter().map(|s| s[0]).collect();
        keys.extend(forced.iter().copied().filter(|x| *x > first && *x < last));
        keys.sort_by(f64::total_cmp);
        keys.dedup_by(|a, b| (*a - *b).abs() < 1e-9);
        let mut edges = vec![keys[0]];
        for pair in keys.windows(2) {
            let (sa, sb) = (self.at(pair[0]), self.at(pair[1]));
            let step = (sb[0] - sa[0])
                .abs()
                .max(((sb[3] + sb[1]) - (sa[3] + sa[1])).abs())
                .max(((sb[3] - sb[2]) - (sa[3] - sa[2])).abs());
            let n = ((pair[1] - pair[0]) / SEGMENT_MAX_LEN)
                .max(step / SEGMENT_MAX_STEP)
                .ceil()
                .max(1.0) as usize;
            for i in 1..=n {
                edges.push(pair[0] + (pair[1] - pair[0]) * i as f64 / n as f64);
            }
        }
        edges
    }
}

fn quantise(v: f64) -> f64 {
    (v * 16.0).round() / 16.0
}

fn quantise_box(b: [f64; 6]) -> [f64; 6] {
    b.map(quantise)
}

/// `a` minus `cut`, as up to six boxes.
fn subtract(a: [f64; 6], cut: [f64; 6]) -> Vec<[f64; 6]> {
    if !(0..3).all(|i| a[i] < cut[i + 3] && cut[i] < a[i + 3]) {
        return vec![a];
    }
    let mut out = Vec::new();
    let mut rest = a;
    for axis in 0..3 {
        if rest[axis] < cut[axis] {
            let mut piece = rest;
            piece[axis + 3] = cut[axis];
            out.push(piece);
            rest[axis] = cut[axis];
        }
        if rest[axis + 3] > cut[axis + 3] {
            let mut piece = rest;
            piece[axis] = cut[axis + 3];
            out.push(piece);
            rest[axis + 3] = cut[axis + 3];
        }
    }
    out
}

/// Box with its top face inset (`front` at +X, `back` at -X, `lo`/`hi` at the Y faces), as a full
/// lower half plus an upper half at the mean inset.
fn tapered(b: [f64; 6], front: f64, back: f64, lo: f64, hi: f64) -> [[f64; 6]; 2] {
    let mid = (b[2] + b[5]) / 2.0;
    [
        [b[0], b[1], b[2], b[3], b[4], mid],
        [
            b[0] + back / 2.0,
            b[1] + lo / 2.0,
            mid,
            b[3] - front / 2.0,
            b[4] - hi / 2.0,
            b[5],
        ],
    ]
}

/// Mirror a Blender-frame box (+Y starboard) into Unreal local (+Y right).
fn flip_y(b: [f64; 6]) -> [f64; 6] {
    [b[0], -b[4], b[2], b[3], -b[1], b[5]]
}

/// Bridge tiers of both hulls: `(x0, x1, half_width, height, front_slope)` in Blender metres.
const BRIDGE_TIERS: [(f64, f64, f64, f64, f64); 4] = [
    (-590.0, -80.0, 88.0, 34.0, 70.0),
    (-500.0, -170.0, 62.0, 34.0, 55.0),
    (-450.0, -260.0, 46.0, 30.0, 62.0),
    (-415.0, -320.0, 22.0, 22.0, 40.0),
];

fn bridge_boxes(profile: &Profile, shift: [f64; 2]) -> Vec<[f64; 6]> {
    let mut z = profile.deck_z(-336.0) + 14.0;
    let mut out = Vec::new();
    for (x0, x1, hw, h, fs) in BRIDGE_TIERS {
        let b = [
            x0 + shift[0],
            shift[1] - hw,
            z,
            x1 + shift[0],
            shift[1] + hw,
            z + h,
        ];
        out.extend(tapered(b, fs, 12.0, 14.0, 14.0).map(flip_y));
        z += h;
    }
    out
}

fn aurora_profile() -> Profile {
    Profile {
        stations: vec![
            [-1380.0, 270.0, 62.0, 150.0, 0.0],
            [-1300.0, 270.0, 62.0, 150.0, 0.0],
            [-900.0, 285.0, 62.0, 156.0, 0.0],
            [0.0, 275.0, 58.0, 148.0, 0.0],
            [800.0, 270.0, 48.0, 134.0, 0.0],
            [1050.0, 250.0, 36.0, 112.0, 0.0],
            [1200.0, 214.0, 26.0, 88.0, 0.0],
            [1330.0, 160.0, 18.0, 62.0, 0.0],
            [1400.0, 120.0, 14.0, 44.0, 0.0],
        ],
        shoulder: 0.3,
        chamfer_drop: 3.0,
        chamfer_half_width: 0.89,
        deck_half_width: 0.78,
    }
}

fn bastion_profile() -> Profile {
    // Art stations scaled like hero_bastion7.py: W*1.12, Ht*1.55, Hb*1.6, zc*1.3.
    let raw = [
        [-1380.0, 118.0, 96.0, 70.0, 22.0],
        [-1250.0, 150.0, 118.0, 92.0, 22.0],
        [-900.0, 148.0, 104.0, 88.0, 14.0],
        [-300.0, 140.0, 96.0, 84.0, 8.0],
        [300.0, 130.0, 84.0, 76.0, 0.0],
        [700.0, 112.0, 62.0, 62.0, -10.0],
        [1000.0, 108.0, 46.0, 50.0, -20.0],
        [1180.0, 104.0, 38.0, 44.0, -26.0],
        [1330.0, 96.0, 30.0, 36.0, -30.0],
        [1400.0, 84.0, 24.0, 30.0, -34.0],
    ];
    Profile {
        stations: raw
            .iter()
            .map(|s| [s[0], s[1] * 1.12, s[2] * 1.55, s[3] * 1.6, s[4] * 1.3])
            .collect(),
        shoulder: 0.42,
        chamfer_drop: 4.0,
        chamfer_half_width: 0.74,
        deck_half_width: 0.54,
    }
}

fn aurora_boxes() -> Vec<[f64; 6]> {
    let p = aurora_profile();
    let mut cuts = Vec::new();
    let mut forced = vec![SPINE_X.0, SPINE_X.1];
    // Flank maintenance recesses open to Unreal +Y.
    for (xa, xb) in AURORA_RECESSES {
        let s = p.at((xa + xb) / 2.0);
        let (w, ht, hb, zc) = (s[0], s[1], s[2], s[3]);
        cuts.push([
            xa,
            w - AURORA_RECESS_DEPTH,
            zc - 0.38 * hb,
            xb,
            1000.0,
            zc + ht * p.shoulder - 6.0,
        ]);
        forced.extend([xa, xb]);
    }
    // Twin lateral hangar bays open to Unreal -Y, separated by an 80 m solid divider [-670, -590].
    for (xa, xb) in AURORA_HANGAR_BAYS_X {
        cuts.push([
            xa,
            AURORA_HANGAR_Y.0,
            AURORA_HANGAR_Z.0,
            xb,
            AURORA_HANGAR_Y.1,
            AURORA_HANGAR_Z.1,
        ]);
        forced.extend([xa, xb]);
    }
    let mut boxes = hull_body(&p, &forced, &cuts);

    boxes.extend(bridge_boxes(&p, [-470.0, 150.0]));

    // Outboard gun sponsons: (x, z_top, length); the Blender +Y side skips two of them.
    for sd in [-1.0, 1.0] {
        for (x, z1, len) in [
            (880.0, -8.0, 70.0),
            (700.0, -34.0, 90.0),
            (330.0, 6.0, 80.0),
            (-200.0, -26.0, 110.0),
            (-540.0, -2.0, 70.0),
            (-880.0, -30.0, 100.0),
            (-1130.0, -10.0, 70.0),
        ] {
            if sd > 0.0 && (x == -540.0 || x == -880.0) {
                continue;
            }
            let wd = p.at(x)[0];
            let (y0, y1, lo, hi) = if sd < 0.0 {
                (-wd - 28.0, -wd + 2.0, 12.0, 0.0)
            } else {
                (wd - 2.0, wd + 28.0, 0.0, 12.0)
            };
            let b = [x - len / 2.0, y0, z1 - 46.0, x + len / 2.0, y1, z1];
            boxes.extend(tapered(b, 14.0, 22.0, lo, hi).map(flip_y));
        }
    }
    boxes
}

fn bastion_bay_cut() -> [f64; 6] {
    let p = bastion_profile();
    // Starboard flank hangar bay (open to Unreal -Y), sized at the bay mid-point like the art.
    let xm = (BASTION_BAY_X.0 + BASTION_BAY_X.1) / 2.0;
    let s = p.at(xm);
    let (w, ht, hb, zc) = (s[0], s[1], s[2], s[3]);
    let r4 = zc + ht * p.shoulder - 8.0;
    let r5 = zc - 0.38 * hb;
    [
        BASTION_BAY_X.0,
        -1000.0,
        r4 + (r5 - r4) * 0.98,
        BASTION_BAY_X.1,
        -(w - BASTION_BAY_DEPTH),
        r4 + (r5 - r4) * 0.34,
    ]
}

fn bastion_boxes() -> Vec<[f64; 6]> {
    let p = bastion_profile();
    let forced = [SPINE_X.0, SPINE_X.1, BASTION_BAY_X.0, BASTION_BAY_X.1];
    let bay = bastion_bay_cut();
    let mut boxes = hull_body(&p, &forced, &[bay]);

    boxes.extend(bridge_boxes(&p, [0.0, 0.0]));
    let zt = p.deck_z(-740.0) + 2.0;
    boxes.extend(tapered(
        [-830.0, -62.0, zt - 1.0, -650.0, 62.0, zt + 6.0],
        6.0,
        6.0,
        6.0,
        6.0,
    ));
    for (y, z) in [(-70.0, 62.0), (70.0, 62.0), (-70.0, -18.0), (70.0, -18.0)] {
        boxes.push([-1460.0, y - 48.0, z - 48.0, -1380.0, y + 48.0, z + 48.0]);
    }
    boxes
}

/// Hull slabs per segment with the spine, minus `cuts`.
fn hull_body(p: &Profile, forced: &[f64], cuts: &[[f64; 6]]) -> Vec<[f64; 6]> {
    let cuts: Vec<[f64; 6]> = cuts.iter().map(|c| quantise_box(*c)).collect();
    let mut boxes = Vec::new();
    let edges = p.edges(forced);
    for pair in edges.windows(2) {
        let (xa, xb) = (quantise(pair[0]), quantise(pair[1]));
        let (sa, sb) = (p.slabs(p.at(pair[0])), p.slabs(p.at(pair[1])));
        let mut segment: Vec<[f64; 6]> = (0..4)
            .map(|i| {
                let hw = quantise(sa[i].2.max(sb[i].2));
                [
                    xa,
                    -hw,
                    quantise(sa[i].0.min(sb[i].0)),
                    xb,
                    hw,
                    quantise(sa[i].1.max(sb[i].1)),
                ]
            })
            .collect();
        if pair[0] >= SPINE_X.0 - 1e-9 && pair[1] <= SPINE_X.1 + 1e-9 {
            let (ta, tb) = (p.at(pair[0]), p.at(pair[1]));
            let low = (ta[3] + ta[1]).min(tb[3] + tb[1]) - p.chamfer_drop;
            let top = (ta[3] + ta[1]).max(tb[3] + tb[1]) + SPINE_HEIGHT;
            segment.push([
                xa,
                -SPINE_HALF_WIDTH,
                quantise(low),
                xb,
                SPINE_HALF_WIDTH,
                quantise(top),
            ]);
        }
        for slab in segment {
            let mut pieces = vec![slab];
            for cut in &cuts {
                pieces = pieces.into_iter().flat_map(|b| subtract(b, *cut)).collect();
            }
            boxes.extend(pieces);
        }
    }
    boxes
}

struct HullData {
    origin: [f32; 3],
    cos: f32,
    sin: f32,
    boxes: Vec<LocalBox>,
    bound: LocalBox,
}

impl HullData {
    fn new(origin: [f32; 3], cos: f32, sin: f32, raw: Vec<[f64; 6]>) -> Self {
        let boxes: Vec<LocalBox> = raw
            .into_iter()
            .map(|b| quantise_box(b).map(|v| v as f32))
            .collect();
        let mut bound = boxes[0];
        for b in &boxes {
            for i in 0..3 {
                bound[i] = bound[i].min(b[i]);
                bound[i + 3] = bound[i + 3].max(b[i + 3]);
            }
        }
        Self {
            origin,
            cos,
            sin,
            boxes,
            bound,
        }
    }

    /// Server position to carrier-local Unreal metres.
    fn to_local(&self, p: Vec3) -> Vec3 {
        let d = Vec3::new(
            -p.z - self.origin[0],
            p.x - self.origin[1],
            p.y - self.origin[2],
        );
        Vec3::new(
            d.x * self.cos + d.y * self.sin,
            -d.x * self.sin + d.y * self.cos,
            d.z,
        )
    }

    fn to_server(&self, l: Vec3) -> Vec3 {
        let ue = self.dir_to_ue(l);
        Vec3::new(
            ue.y + self.origin[1],
            ue.z + self.origin[2],
            -(ue.x + self.origin[0]),
        )
    }

    fn dir_to_ue(&self, l: Vec3) -> Vec3 {
        Vec3::new(
            l.x * self.cos - l.y * self.sin,
            l.x * self.sin + l.y * self.cos,
            l.z,
        )
    }

    /// Local direction to server axes.
    fn dir_to_server(&self, l: Vec3) -> Vec3 {
        let ue = self.dir_to_ue(l);
        Vec3::new(ue.y, ue.z, -ue.x)
    }
}

fn hulls() -> &'static [HullData; 2] {
    static HULLS: std::sync::OnceLock<[HullData; 2]> = std::sync::OnceLock::new();
    HULLS.get_or_init(|| {
        [
            HullData::new(AURORA_ORIGIN, 1.0, 0.0, aurora_boxes()),
            HullData::new(BASTION_ORIGIN, BASTION_COS, BASTION_SIN, bastion_boxes()),
        ]
    })
}

fn hull_data(hull: Hull) -> &'static HullData {
    &hulls()[hull as usize]
}

/// Collision boxes of `hull` in carrier-local Unreal metres.
pub fn hull_boxes(hull: Hull) -> &'static [LocalBox] {
    &hull_data(hull).boxes
}

/// First contact of a swept ship sphere with the hull boxes.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct HullContact {
    /// Fraction of the segment at first contact (`0` when the start is already inside).
    pub t: f32,
    /// Unit surface normal in server axes, pointing out of the hull.
    pub normal: Vec3,
    /// Distance along `normal` from the contact point to the nearest free space.
    pub depth: f32,
    pub hull: Hull,
}

#[derive(Clone, Copy)]
struct LocalContact {
    t: f32,
    normal: Vec3,
    depth: f32,
}

fn unit(axis: usize, sign: f32) -> Vec3 {
    let mut v = [0.0; 3];
    v[axis] = sign;
    Vec3::from(v)
}

/// Nearest-face ejection of `p` from the `radius`-inflated box, if it is strictly inside.
fn eject_from_box(p: Vec3, b: &LocalBox, radius: f32) -> Option<(Vec3, f32)> {
    let p = p.to_array();
    let mut best: Option<(Vec3, f32)> = None;
    for i in 0..3 {
        let (lo, hi) = (b[i] - radius, b[i + 3] + radius);
        if p[i] <= lo || p[i] >= hi {
            return None;
        }
        for (depth, sign) in [(p[i] - lo, -1.0), (hi - p[i], 1.0)] {
            if best.is_none_or(|(_, d)| depth < d) {
                best = Some((unit(i, sign), depth));
            }
        }
    }
    best
}

fn contact_with_box(p0: Vec3, d: Vec3, b: &LocalBox, radius: f32) -> Option<LocalContact> {
    if let Some((normal, depth)) = eject_from_box(p0, b, radius) {
        return Some(LocalContact {
            t: 0.0,
            normal,
            depth,
        });
    }
    let (p, dv) = (p0.to_array(), d.to_array());
    let (mut t_near, mut t_far, mut axis) = (f32::NEG_INFINITY, f32::INFINITY, 0);
    let (mut lo, mut hi) = ([0.0; 3], [0.0; 3]);
    for i in 0..3 {
        lo[i] = b[i] - radius;
        hi[i] = b[i + 3] + radius;
        if dv[i].abs() < 1e-9 {
            if p[i] <= lo[i] || p[i] >= hi[i] {
                return None;
            }
            continue;
        }
        let (mut t0, mut t1) = ((lo[i] - p[i]) / dv[i], (hi[i] - p[i]) / dv[i]);
        if t0 > t1 {
            std::mem::swap(&mut t0, &mut t1);
        }
        if t0 > t_near {
            t_near = t0;
            axis = i;
        }
        t_far = t_far.min(t1);
    }
    if !(0.0..=1.0).contains(&t_near) || t_near >= t_far {
        return None;
    }
    let q = (p0 + d * t_near).to_array();
    let mut normal = unit(axis, if dv[axis] > 0.0 { -1.0 } else { 1.0 });
    let mut depth = 0.0;
    // Shallow lateral penetration means the ship is skimming a seam, not hitting the end face.
    // A zero-radius ray must not read thin slabs as grazes, or normals flip by 90 degrees.
    let mut graze = GRAZE_DEPTH.min(radius * 0.75);
    for i in (0..3).filter(|&i| i != axis) {
        let (below, above) = (q[i] - lo[i], hi[i] - q[i]);
        let (pen, sign) = if below < above {
            (below, -1.0)
        } else {
            (above, 1.0)
        };
        if pen < graze {
            graze = pen;
            depth = pen.max(0.0);
            normal = unit(i, sign);
        }
    }
    Some(LocalContact {
        t: t_near,
        normal,
        depth,
    })
}

/// Closest contact of the `radius`-inflated segment `from -> to` (server axes) with a single `hull`.
/// A start inside a box reports `t = 0` with the ejection normal.
pub fn sweep_hull(hull_kind: Hull, from: Vec3, to: Vec3, radius: f32) -> Option<HullContact> {
    let hull = hull_data(hull_kind);
    let (p0, p1) = (hull.to_local(from), hull.to_local(to));
    contact_with_box(p0, p1 - p0, &hull.bound, radius)?;
    let mut best: Option<LocalContact> = None;
    for b in &hull.boxes {
        let Some(c) = contact_with_box(p0, p1 - p0, b, radius) else {
            continue;
        };
        if best.is_none_or(|o| (c.t, c.depth) < (o.t, o.depth)) {
            best = Some(c);
        }
    }
    best.map(|c| HullContact {
        t: c.t,
        normal: hull.dir_to_server(c.normal),
        depth: c.depth,
        hull: hull_kind,
    })
}

/// Closest contact of the `radius`-inflated segment `from -> to` (server axes) with either hull.
/// A start inside a box reports `t = 0` with the ejection normal.
pub fn sweep_hulls(from: Vec3, to: Vec3, radius: f32) -> Option<HullContact> {
    [Hull::Aurora, Hull::Bastion]
        .into_iter()
        .filter_map(|kind| sweep_hull(kind, from, to, radius))
        .min_by(|a, b| {
            (a.t, a.depth)
                .partial_cmp(&(b.t, b.depth))
                .unwrap_or(std::cmp::Ordering::Equal)
        })
}

/// Zero-radius hull hit of the ray segment `from -> to` (server axes).
pub fn raycast_hulls(from: [f32; 3], to: [f32; 3]) -> Option<HullContact> {
    sweep_hulls(Vec3::from(from), Vec3::from(to), 0.0)
}

/// Predictive hull-avoidance probe for bot steering (server axes).
/// Returns `(t, normal)` where `t in [0, 1]` is first contact fraction along `from -> to`.
pub fn probe_hull_clearance(from: [f32; 3], to: [f32; 3], radius: f32) -> Option<(f32, [f32; 3])> {
    sweep_hulls(Vec3::from(from), Vec3::from(to), radius).map(|c| (c.t, c.normal.to_array()))
}

/// True inside `team`'s own carrier hangar bay (`1` Aurora twin `-Y` bays excluding the 80 m
/// divider, otherwise Bastion), including the doorway apron.
pub fn is_in_team_hangar_zone(team: u8, pos: Vec3) -> bool {
    match hull_of_team(team) {
        Hull::Aurora => {
            let l = hull_data(Hull::Aurora).to_local(pos);
            let in_yz = (AURORA_HANGAR_Y.0 as f32..=AURORA_HANGAR_Y.1 as f32 + 1.0).contains(&l.y)
                && (AURORA_HANGAR_Z.0 as f32 - 1.0..=AURORA_HANGAR_Z.1 as f32 + 1.0).contains(&l.z);
            in_yz
                && AURORA_HANGAR_BAYS_X
                    .iter()
                    .any(|&(xa, xb)| (xa as f32 - 1.0..=xb as f32 + 1.0).contains(&l.x))
        }
        Hull::Bastion => {
            let l = hull_data(Hull::Bastion).to_local(pos).to_array();
            let (lo, hi) = ([-130.0, -250.0, -80.0], [410.0, -30.0, 90.0]);
            (0..3).all(|i| (lo[i]..=hi[i]).contains(&l[i]))
        }
    }
}

/// True inside `team`'s torpedo resupply zone. For Aurora, the two lateral bays form two disjoint
/// zones (Bay 01 `x >= -590` and Bay 02 `x <= -670`), strictly excluding the 80 m solid divider.
pub fn is_in_team_resupply_zone(team: u8, pos: Vec3, range: f32) -> bool {
    match hull_of_team(team) {
        Hull::Aurora => {
            let local_x = hull_data(Hull::Aurora).to_local(pos).x;
            let (b0_min, _) = AURORA_HANGAR_BAYS_X[0];
            let (_, b1_max) = AURORA_HANGAR_BAYS_X[1];
            if local_x >= b0_min as f32 {
                is_in_team_hangar_zone(team, pos) || pos.distance(human_spawn(0)) <= range
            } else if local_x <= b1_max as f32 {
                is_in_team_hangar_zone(team, pos) || pos.distance(human_spawn(1)) <= range
            } else {
                false
            }
        }
        Hull::Bastion => pos.distance(bot_spawn(0)) <= range || is_in_team_hangar_zone(team, pos),
    }
}

/// Safe interior docking slabs in hull-local coordinates (metres).
const AURORA_SLABS_X: [(f32, f32); 2] = [(-560.0, -370.0), (-890.0, -700.0)];
const AURORA_SLAB_Y: (f32, f32) = (-270.0, -180.0);
const BASTION_SLAB_X: (f32, f32) = (55.0, 225.0);
const BASTION_SLAB_Y: (f32, f32) = (-140.0, -65.0);
/// Vertical offset above hangar floor top (`DEFAULT_SHIP_RADIUS + 0.25 m`).
pub const PAD_HEIGHT_ABOVE_FLOOR: f32 = 4.25;
/// Single-layer pad slot layout per team: 8 columns × 2 rows per Aurora bay (32 slots),
/// 8 columns × 3 rows on Bastion (24 slots), all spaced ≥ 20 m apart.
const AURORA_PAD_COLS: u32 = 8;
const AURORA_PAD_ROWS_Y: [f32; 2] = [-250.0, -220.0];
const BASTION_PAD_COLS: u32 = 8;
const BASTION_PAD_ROWS_Y: [f32; 3] = [-125.0, -100.0, -75.0];

fn bastion_floor_and_ceil_z() -> (f32, f32) {
    let bay = bastion_bay_cut();
    (quantise(bay[2]) as f32, quantise(bay[5]) as f32)
}

/// True when `pos` (server axes) lies inside `team`'s safe interior hangar docking slab
/// (hull-local X/Y inside the bay slab, Z between floor top and ceiling).
pub fn is_in_interior_footprint(team: u8, pos: Vec3) -> bool {
    match hull_of_team(team) {
        Hull::Aurora => {
            let l = hull_data(Hull::Aurora).to_local(pos);
            let in_yz = (AURORA_SLAB_Y.0..=AURORA_SLAB_Y.1).contains(&l.y)
                && (AURORA_HANGAR_Z.0 as f32..=AURORA_HANGAR_Z.1 as f32).contains(&l.z);
            in_yz
                && AURORA_SLABS_X
                    .iter()
                    .any(|&(xa, xb)| (xa..=xb).contains(&l.x))
        }
        Hull::Bastion => {
            let l = hull_data(Hull::Bastion).to_local(pos);
            let (floor_z, ceil_z) = bastion_floor_and_ceil_z();
            (BASTION_SLAB_X.0..=BASTION_SLAB_X.1).contains(&l.x)
                && (BASTION_SLAB_Y.0..=BASTION_SLAB_Y.1).contains(&l.y)
                && (floor_z..=ceil_z).contains(&l.z)
        }
    }
}

fn aurora_pad_in_bay(bay_idx: usize, slot: u32) -> Vec3 {
    let (xa, xb) = AURORA_SLABS_X[bay_idx & 1];
    let col = slot % AURORA_PAD_COLS;
    let row = (slot / AURORA_PAD_COLS) as usize % AURORA_PAD_ROWS_Y.len();
    let step_x = (xb - xa - 40.0) / (AURORA_PAD_COLS - 1) as f32;
    let x = xa + 20.0 + col as f32 * step_x;
    let y = AURORA_PAD_ROWS_Y[row];
    let z = AURORA_HANGAR_Z.0 as f32 + PAD_HEIGHT_ABOVE_FLOOR;
    aurora_to_server([x, y, z])
}

/// Deterministic landing pad in server axes for `(team, pid)` on `team`'s carrier hangar floor.
pub fn landed_pad(team: u8, pid: u32) -> Vec3 {
    match hull_of_team(team) {
        Hull::Aurora => {
            let bay = (pid as usize) & 1;
            aurora_pad_in_bay(bay, pid >> 1)
        }
        Hull::Bastion => {
            let col = pid % BASTION_PAD_COLS;
            let row = (pid / BASTION_PAD_COLS) as usize % BASTION_PAD_ROWS_Y.len();
            let step_x =
                (BASTION_SLAB_X.1 - BASTION_SLAB_X.0 - 30.0) / (BASTION_PAD_COLS - 1) as f32;
            let x = BASTION_SLAB_X.0 + 15.0 + col as f32 * step_x;
            let y = BASTION_PAD_ROWS_Y[row];
            let (floor_z, _) = bastion_floor_and_ceil_z();
            bastion_to_server([x, y, floor_z + PAD_HEIGHT_ABOVE_FLOOR])
        }
    }
}

/// Maximum distance (metres) outside an own carrier bay mouth from which a player may
/// request an exterior docking approach.
pub const EXTERIOR_DOCK_RANGE: f32 = 600.0;

/// Exterior docking approach waypoints for a selected bay (server axes).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ExteriorDockPlan {
    pub bay_idx: usize,
    pub mouth: Vec3,
    pub above_pad: Vec3,
    pub pad: Vec3,
}

fn legacy_asteroids() -> &'static [Obstacle] {
    static ASTEROIDS: std::sync::OnceLock<Vec<Obstacle>> = std::sync::OnceLock::new();
    ASTEROIDS.get_or_init(|| {
        default_arena_obstacles()
            .into_iter()
            .filter(|o| !o.is_station && o.radius > ASTEROID_MIN_RADIUS)
            .collect()
    })
}

fn asteroids_block_sweep(from: Vec3, to: Vec3, ship_radius: f32) -> bool {
    legacy_asteroids().iter().any(|o| {
        crate::sphere_sweep_hit(from, to, Vec3::from(o.center), o.radius + ship_radius).is_some()
    })
}

fn team_bay_mouths(team: u8) -> ([Option<(usize, Vec3)>; 2], Vec3) {
    let launch = Vec3::from(launch_direction(team));
    match hull_of_team(team) {
        Hull::Aurora => {
            let z = ((AURORA_HANGAR_Z.0 + AURORA_HANGAR_Z.1) * 0.5) as f32;
            let y = AURORA_HANGAR_Y.0 as f32;
            let m0 = aurora_to_server([
                ((AURORA_HANGAR_BAYS_X[0].0 + AURORA_HANGAR_BAYS_X[0].1) * 0.5) as f32,
                y,
                z,
            ]);
            let m1 = aurora_to_server([
                ((AURORA_HANGAR_BAYS_X[1].0 + AURORA_HANGAR_BAYS_X[1].1) * 0.5) as f32,
                y,
                z,
            ]);
            ([Some((0, m0)), Some((1, m1))], launch)
        }
        Hull::Bastion => {
            let (floor_z, ceil_z) = bastion_floor_and_ceil_z();
            let xm = (BASTION_SLAB_X.0 + BASTION_SLAB_X.1) * 0.5;
            let m0 = bastion_to_server([xm, -250.0, (floor_z + ceil_z) * 0.5]);
            ([Some((0, m0)), None], launch)
        }
    }
}

/// Computes an exterior docking approach plan for `(team, pid)` from `pos` if `pos` is within
/// `EXTERIOR_DOCK_RANGE` of the nearest own bay mouth, on the mouth side (`(pos - mouth) · launch >= 0`),
/// and the swept path `pos -> mouth` is clear of both carrier hulls and asteroid obstacles.
pub fn exterior_dock_plan(team: u8, pid: u32, pos: Vec3) -> Option<ExteriorDockPlan> {
    let (mouths, launch) = team_bay_mouths(team);
    let (bay_idx, mouth) = mouths.into_iter().flatten().min_by(|a, b| {
        pos.distance_squared(a.1)
            .total_cmp(&pos.distance_squared(b.1))
    })?;
    if pos.distance(mouth) > EXTERIOR_DOCK_RANGE {
        return None;
    }
    if (pos - mouth).dot(launch) < 0.0 {
        return None;
    }
    if sweep_hulls(pos, mouth, crate::DEFAULT_SHIP_RADIUS).is_some() {
        return None;
    }
    if asteroids_block_sweep(pos, mouth, crate::DEFAULT_SHIP_RADIUS) {
        return None;
    }
    let hull = hull_of_team(team);
    let pad = match hull {
        Hull::Aurora => aurora_pad_in_bay(bay_idx, pid >> 1),
        Hull::Bastion => landed_pad(team, pid),
    };
    let data = hull_data(hull);
    let pad_local = data.to_local(pad);
    let mouth_local = data.to_local(mouth);
    let above_pad = data.to_server(Vec3::new(pad_local.x, pad_local.y, mouth_local.z));
    Some(ExteriorDockPlan {
        bay_idx,
        mouth,
        above_pad,
        pad,
    })
}

/// True when `team` may request docking from `pos`: either already inside the interior hangar
/// footprint or eligible for an exterior approach to the nearest own bay mouth.
pub fn can_request_dock(team: u8, pos: Vec3) -> bool {
    is_in_interior_footprint(team, pos) || exterior_dock_plan(team, 0, pos).is_some()
}

/// Pad target for an in-bay landing approach: stays in the same Aurora bay the ship is currently
/// inside so the autopilot never crosses the 80 m solid divider between Bay 01 and Bay 02.
pub(crate) fn approach_pad(team: u8, pid: u32, pos: Vec3) -> Vec3 {
    match hull_of_team(team) {
        Hull::Aurora => {
            let l = hull_data(Hull::Aurora).to_local(pos);
            let bay = usize::from(l.x <= AURORA_HANGAR_BAYS_X[1].1 as f32);
            aurora_pad_in_bay(bay, pid >> 1)
        }
        Hull::Bastion => landed_pad(team, pid),
    }
}

/// True inside the enclosed Aurora hangar or Bastion starboard launch bay, including the doorway
/// aprons, where hull contact is harmless.
pub fn is_in_hangar_zone(pos: [f32; 3]) -> bool {
    let pos = Vec3::from(pos);
    is_in_team_hangar_zone(1, pos) || is_in_team_hangar_zone(2, pos)
}

/// How far a `radius` ship at `pos` must move to clear the hull boxes (`0` when free).
pub fn hull_penetration(pos: [f32; 3], radius: f32) -> f32 {
    let pos = Vec3::from(pos);
    separate_from_hulls(pos, radius).distance(pos)
}

/// Exit of a point stuck inside merged `radius`-inflated boxes: the nearest free point along a
/// coordinate axis. Merging the intervals makes adjacent slabs act as one, so seams cannot trap it.
fn axis_exit(p: Vec3, boxes: &[LocalBox], radius: f32) -> Option<Vec3> {
    let pa = p.to_array();
    let mut best: Option<(Vec3, f32)> = None;
    for axis in 0..3 {
        let mut spans: Vec<(f32, f32)> = boxes
            .iter()
            .filter(|b| {
                (0..3)
                    .filter(|&i| i != axis)
                    .all(|i| pa[i] > b[i] - radius && pa[i] < b[i + 3] + radius)
            })
            .map(|b| (b[axis] - radius, b[axis + 3] + radius))
            .collect();
        spans.sort_by(|a, b| a.0.total_cmp(&b.0));
        let mut merged: Vec<(f32, f32)> = Vec::new();
        for (lo, hi) in spans {
            match merged.last_mut() {
                Some(last) if lo <= last.1 + 2.0 * SEPARATION_MARGIN => last.1 = last.1.max(hi),
                _ => merged.push((lo, hi)),
            }
        }
        let Some(&(lo, hi)) = merged.iter().find(|s| pa[axis] > s.0 && pa[axis] < s.1) else {
            continue;
        };
        for target in [lo - SEPARATION_MARGIN, hi + SEPARATION_MARGIN] {
            let mut q = pa;
            q[axis] = target;
            let q = Vec3::from(q);
            let moved = (target - pa[axis]).abs();
            let free = boxes.iter().all(|b| eject_from_box(q, b, radius).is_none());
            if free && best.is_none_or(|(_, d)| moved < d) {
                best = Some((q, moved));
            }
        }
    }
    best.map(|(q, _)| q)
}

/// Moves `pos` out of every `radius`-inflated hull box: shallow nearest-face passes first, then
/// the shortest axis exit for anything still buried (deep penetration).
pub fn separate_from_hulls(pos: Vec3, radius: f32) -> Vec3 {
    let mut pos = pos;
    for hull in hulls() {
        let mut local = hull.to_local(pos);
        let mut moved = false;
        for _ in 0..MAX_SEPARATION_PASSES {
            let exit = hull
                .boxes
                .iter()
                .filter_map(|b| eject_from_box(local, b, radius))
                .min_by(|a, b| a.1.total_cmp(&b.1));
            let Some((normal, depth)) = exit else { break };
            local += normal * (depth + SEPARATION_MARGIN);
            moved = true;
        }
        if let Some(q) = axis_exit(local, &hull.boxes, radius) {
            local = q;
            moved = true;
        }
        if moved {
            pos = hull.to_server(local);
        }
    }
    pos
}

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

/// Spawn point for `team` (`1` Aurora hangar, otherwise Bastion launch bay) keyed by `slot`.
pub fn carrier_spawn(team: u8, slot: usize) -> [f32; 3] {
    let slot = slot as u32;
    match team {
        1 => human_spawn(slot),
        _ => bot_spawn(slot),
    }
    .to_array()
}

/// Hull owned by `team` (`1` Aurora, otherwise Bastion).
pub fn hull_of_team(team: u8) -> Hull {
    if team == 1 {
        Hull::Aurora
    } else {
        Hull::Bastion
    }
}

/// Team owning `hull` (`1` Aurora, `2` Bastion).
pub fn team_of_hull(hull: Hull) -> u8 {
    match hull {
        Hull::Aurora => crate::TEAM_AURORA,
        Hull::Bastion => crate::TEAM_BASTION,
    }
}

/// Height above/below the hull surface at which subsystems are anchored.
const ANCHOR_LIFT: f32 = 3.0;
/// Hull-local `(x, side_sign, z)` flank anchors of `[shield_gen x2]`, one port (`-1`) and one
/// starboard (`+1`), mid-ship and clear of lateral hangar mouths, flank recesses, and sponsons.
const AURORA_SHIELD_FLANKS: [(f32, f32, f32); 2] = [(215.0, 1.0, -18.0), (215.0, -1.0, -18.0)];
const BASTION_SHIELD_FLANKS: [(f32, f32, f32); 2] = [(-280.0, 1.0, 15.0), (-280.0, -1.0, 15.0)];
/// Hull-local `(x, y)` deck columns of `[dorsal_turret x4]`.
const AURORA_DECK_COLUMNS: [(f32, f32); 4] = [
    (-230.0, 65.0),
    (-230.0, -65.0),
    (650.0, 65.0),
    (650.0, -65.0),
];
const BASTION_DECK_COLUMNS: [(f32, f32); 4] = [
    (-420.0, 70.0),
    (-420.0, -70.0),
    (280.0, 70.0),
    (280.0, -70.0),
];
/// Total static subsystem anchors per carrier (`OUTER_ANCHOR_COUNT` outer + 1 internal core).
pub const SUBSYSTEM_ANCHOR_COUNT: usize = 19;
/// Outer static subsystem anchors per carrier (everything except the internal core).
pub const OUTER_ANCHOR_COUNT: usize = 18;
/// Index ranges inside [`subsystem_anchors`].
pub const ANCHOR_SHIELDS: std::ops::Range<usize> = 0..2;
pub const ANCHOR_DECK_TURRETS: std::ops::Range<usize> = 2..6;
pub const ANCHOR_VENTRAL_TURRETS: std::ops::Range<usize> = 6..8;
pub const ANCHOR_FLANK_TURRETS: std::ops::Range<usize> = 8..12;
pub const ANCHOR_STERN_TURRETS: std::ops::Range<usize> = 12..14;
pub const ANCHOR_TURRETS: std::ops::Range<usize> = 2..14;
pub const ANCHOR_ENGINES: std::ops::Range<usize> = 14..18;
pub const ANCHOR_CORE: usize = 18;

/// Hull-local `(x, y)` ventral keel columns of `[ventral_turret x2]`, avoiding lateral hangar bays.
const AURORA_VENTRAL_COLUMNS: [(f32, f32); 2] = [(500.0, 0.0), (-250.0, 0.0)];
const BASTION_VENTRAL_COLUMNS: [(f32, f32); 2] = [(400.0, 0.0), (-450.0, 0.0)];
/// Hull-local `(x, side, z)` flank turret probes (`side = +1` starboard / `-1` port),
/// fore and aft of the mid-ship shield generators and clear of hangar bays, recesses, and sponsons.
const AURORA_FLANK_TURRETS: [(f32, f32, f32); 4] = [
    (520.0, 1.0, -18.0),
    (520.0, -1.0, -18.0),
    (-100.0, 1.0, -18.0),
    (-100.0, -1.0, -18.0),
];
const BASTION_FLANK_TURRETS: [(f32, f32, f32); 4] = [
    (580.0, 1.0, -10.0),
    (580.0, -1.0, -10.0),
    (-620.0, 1.0, 15.0),
    (-620.0, -1.0, 15.0),
];
/// Hull-local `[x, y, z]` anchors of the 2 stern turrets (`3 m` aft of the stern transom,
/// offset vertically from the engine cluster so they neither occlude engines nor overlap engine spheres).
const AURORA_STERN_TURRETS: [[f32; 3]; 2] = [[-1383.0, -115.0, -90.0], [-1383.0, 115.0, -90.0]];
const BASTION_STERN_TURRETS: [[f32; 3]; 2] = [[-1383.0, -60.0, 140.0], [-1383.0, 60.0, 140.0]];
/// Hull-local `[x, y, z]` anchors of the 4 rear engine targets (`3 m` aft of stern / nacelles).
const AURORA_ENGINE_ANCHORS: [[f32; 3]; 4] = [
    [-1383.0, -170.0, 0.0],
    [-1383.0, -60.0, 0.0],
    [-1383.0, 60.0, 0.0],
    [-1383.0, 170.0, 0.0],
];
const BASTION_ENGINE_ANCHORS: [[f32; 3]; 4] = [
    [-1463.0, -70.0, 62.0],
    [-1463.0, 70.0, 62.0],
    [-1463.0, -70.0, -18.0],
    [-1463.0, 70.0, -18.0],
];

/// Carrier origin in server coordinates (`local [0, 0, 0]`).
pub fn carrier_origin(hull: Hull) -> Vec3 {
    hull_data(hull).to_server(Vec3::ZERO)
}

/// Subsystem anchors in order: `[shield_gen x2, dorsal_turret x4, ventral_turret x2, flank_turret x4,
/// stern_turret x2, engine x4, internal_core]` (19 total; 18 outer + 1 core).
/// Shield generators and flank turrets sit `ANCHOR_LIFT` outboard of the port/starboard hull flanks
/// with horizontal outward local `±Y`; dorsal turrets sit `ANCHOR_LIFT` above the topmost deck
/// surface with outward `+Z` (server `+Y`); ventral turrets sit `ANCHOR_LIFT` below the keel with
/// outward `-Z` (server `-Y`); stern turrets and rear engines sit aft of the stern/nacelles with
/// outward local `-X`; internal core sits at local `[0, 0, 0]`.
pub fn subsystem_anchors(hull: Hull) -> [(Vec3, Vec3); SUBSYSTEM_ANCHOR_COUNT] {
    let data = hull_data(hull);
    let (shield_flanks, deck_columns, ventral_columns, flank_turrets, stern_locals, engine_locals) =
        if hull == Hull::Aurora {
            (
                AURORA_SHIELD_FLANKS,
                AURORA_DECK_COLUMNS,
                AURORA_VENTRAL_COLUMNS,
                AURORA_FLANK_TURRETS,
                AURORA_STERN_TURRETS,
                AURORA_ENGINE_ANCHORS,
            )
        } else {
            (
                BASTION_SHIELD_FLANKS,
                BASTION_DECK_COLUMNS,
                BASTION_VENTRAL_COLUMNS,
                BASTION_FLANK_TURRETS,
                BASTION_STERN_TURRETS,
                BASTION_ENGINE_ANCHORS,
            )
        };
    let up = data.dir_to_server(Vec3::Z);
    let down = data.dir_to_server(-Vec3::Z);
    let aft = data.dir_to_server(-Vec3::X);
    let flank_anchor = |(x, side, z): (f32, f32, f32)| {
        let (outer, inner) = (3000.0 * side, 0.0);
        let from = data.to_server(Vec3::new(x, outer, z));
        let to = data.to_server(Vec3::new(x, inner, z));
        let surface = raycast_hulls(from.to_array(), to.to_array())
            .map_or(0.0, |c| outer + (inner - outer) * c.t);
        let normal = data.dir_to_server(Vec3::new(0.0, side, 0.0));
        (
            data.to_server(Vec3::new(x, surface + side * ANCHOR_LIFT, z)),
            normal,
        )
    };
    let shields = shield_flanks.map(flank_anchor);
    let deck = deck_columns.map(|(x, y)| {
        let (top, bottom) = (3000.0, -3000.0);
        let from = data.to_server(Vec3::new(x, y, top));
        let to = data.to_server(Vec3::new(x, y, bottom));
        let surface = raycast_hulls(from.to_array(), to.to_array())
            .map_or(0.0, |c| top + (bottom - top) * c.t);
        (data.to_server(Vec3::new(x, y, surface + ANCHOR_LIFT)), up)
    });
    let ventral = ventral_columns.map(|(x, y)| {
        let (bottom, top) = (-3000.0, 3000.0);
        let from = data.to_server(Vec3::new(x, y, bottom));
        let to = data.to_server(Vec3::new(x, y, top));
        let surface = raycast_hulls(from.to_array(), to.to_array())
            .map_or(0.0, |c| bottom + (top - bottom) * c.t);
        (data.to_server(Vec3::new(x, y, surface - ANCHOR_LIFT)), down)
    });
    let flanks = flank_turrets.map(flank_anchor);
    let stern = stern_locals.map(|local| (data.to_server(Vec3::from(local)), aft));
    let engines = engine_locals.map(|local| (data.to_server(Vec3::from(local)), aft));
    let core = (data.to_server(Vec3::ZERO), up);
    [
        shields[0], shields[1], deck[0], deck[1], deck[2], deck[3], ventral[0], ventral[1],
        flanks[0], flanks[1], flanks[2], flanks[3], stern[0], stern[1], engines[0], engines[1],
        engines[2], engines[3], core,
    ]
}

/// Outward mount normal (server axes) of the nearest outer subsystem anchor across both hulls
/// within 10 m of `pos` (excludes the internal core).
pub fn outer_mount_normal(pos: Vec3) -> Option<Vec3> {
    const MAX_DIST_SQ: f32 = 10.0 * 10.0;
    let mut best: Option<(f32, Vec3)> = None;
    for hull in [Hull::Aurora, Hull::Bastion] {
        for &(anchor_pos, normal) in &subsystem_anchors(hull)[..OUTER_ANCHOR_COUNT] {
            let d2 = pos.distance_squared(anchor_pos);
            if d2 <= MAX_DIST_SQ && best.is_none_or(|(b, _)| d2 < b) {
                best = Some((d2, normal));
            }
        }
    }
    best.map(|(_, n)| n)
}

/// Local `-Y` of Aurora, out of its lateral hangar mouths (server `-X`).
pub fn aurora_launch_direction() -> [f32; 3] {
    [-1.0, 0.0, 0.0]
}

/// Safe open-space Aurora bomber rearm point for `slot`: interleaved across Bay 01 (`slot & 1 == 0`)
/// and Bay 02 (`slot & 1 == 1`), outside the mouth (`y = -360`, past `aurora_hangar_clear_x`) and
/// within `RESUPPLY_RANGE` (180 m) of that bay's anchor.
pub fn aurora_rearm_point(slot: u32) -> [f32; 3] {
    let (xa, xb) = AURORA_HANGAR_BAYS_X[(slot & 1) as usize];
    let x_center = ((xa + xb) * 0.5) as f32;
    aurora_to_server([x_center, -360.0, -19.0]).to_array()
}

/// Safe open-space bomber rearm point for `team`: within `RESUPPLY_RANGE` (180 m) of spawn and
/// outside the enclosed carrier hull walls so bombers can rearm without hull collisions.
pub fn carrier_rearm_point(team: u8) -> [f32; 3] {
    if team == 1 {
        aurora_rearm_point(0)
    } else {
        let s = bot_spawn(0);
        let d = Vec3::from(launch_direction(team));
        (s + d * 140.0).to_array()
    }
}

/// Unit launch direction out of the hangar of `team` (`0` falls back to Bastion's).
pub fn launch_direction(team: u8) -> [f32; 3] {
    match team {
        1 => aurora_launch_direction(),
        _ => bot_launch_direction(),
    }
}

impl crate::SpaceConfig {
    /// Config for the default `carriers` map: hull and asteroid obstacles plus carrier spawn roles.
    pub fn carriers() -> Self {
        Self {
            obstacles: carriers_obstacles(),
            arena_radius: 8000.0,
            carriers_spawns: true,
            max_speed: 130.0,
            boost_multiplier: 205.0 / 130.0,
            shield_regen_delay: 8.5,
            shield_regen_per_sec: 14.0,
            // Fighters soak ~1.8x more fire so a few hits do not end a sortie.
            shield_damage_mult: 0.5,
            hull_damage_mult: 0.6,
            laser_range: 800.0,
            missile_speed: 320.0,
            missile_lock_range: 700.0,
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
        assert!(near(aurora_to_server([0.0, 0.0, -48.0]), 107.0));
        assert!(near(aurora_to_server([1200.0, 150.0, -48.0]), 107.0));
        assert!(near(aurora_to_server([1300.0, 0.0, -48.0]), 100.0));
        assert!(near(aurora_to_server([-1250.0, 0.0, -48.0]), 100.0));
        assert!(near(bastion_to_server([0.0, 0.0, 0.0]), 125.0));
        assert!(near(bastion_to_server([1200.0, 0.0, 0.0]), 125.0));
        assert!(near(bastion_to_server([1275.0, 0.0, 0.0]), 125.0));
        assert!(near(bastion_to_server([-1255.0, 0.0, 0.0]), 125.0));
    }

    #[test]
    fn welcome_identity_is_stable_and_non_zero() {
        // Pinned from the built constant and cross-checked with an independent FNV-1a 64.
        assert_eq!(CARRIERS_MAP_HASH, fnv1a64(b"popgun-space/carriers/v7"));
        assert_eq!(CARRIERS_MAP_HASH, 0xcbdf_14d9_48f4_d797);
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
        let arena = crate::SpaceConfig::carriers().arena_radius;
        let mut seen = Vec::new();
        for n in 0..256 {
            let p = human_spawn(n);
            let l = hull_data(Hull::Aurora).to_local(p);
            let (xa, xb) = AURORA_HANGAR_BAYS_X[(n & 1) as usize];
            assert!(
                (xa as f32 + 10.0..=xb as f32 - 10.0).contains(&l.x)
                    && (-270.0..=-180.0).contains(&l.y),
                "{n} {l}"
            );
            assert!((-40.0..=2.0).contains(&l.z), "{n} {l}");
            assert!(
                separate_from_hulls(p, 10.0) == p,
                "human {n} inside a hull box"
            );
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
                seen[i + 1..].iter().all(|b| a.distance(*b) > 9.99),
                "duplicate spawn {a}"
            );
        }
        // Bastion first launch slot per contract: local (140, -175, -15).
        assert!(bot_spawn(0).distance(bastion_to_server([140.0, -175.0, -15.0])) < 0.05);
        // Aurora interleaved slots 0 (Bay 01) and 1 (Bay 02).
        assert!(human_spawn(0).distance(aurora_to_server([-465.0, -244.0, -27.0])) < 0.01);
        assert!(human_spawn(1).distance(aurora_to_server([-795.0, -244.0, -27.0])) < 0.01);
    }

    #[test]
    fn hull_spheres_stay_in_bounds_and_off_asteroids() {
        let obstacles = carriers_obstacles();
        let (asteroids, hulls): (Vec<_>, Vec<_>) = obstacles.iter().partition(|o| !o.is_station);
        let arena = crate::SpaceConfig::carriers().arena_radius;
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
        let aurora_y = AURORA_ORIGIN[2] - 48.0;
        let aurora: Vec<_> = obstacles
            .iter()
            .filter(|o| o.is_station && o.center[1] == aurora_y)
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
        // Tips: local +1400 (bow) and -1350 (stern) in server Z.
        let bow = aurora
            .iter()
            .map(|o| o.center[2] - o.radius)
            .fold(f32::INFINITY, f32::min);
        let stern = aurora
            .iter()
            .map(|o| o.center[2] + o.radius)
            .fold(f32::NEG_INFINITY, f32::max);
        assert_eq!(
            (bow, stern),
            (
                aurora_to_server([1400.0, 0.0, 0.0]).z,
                aurora_to_server([-1350.0, 0.0, 0.0]).z,
            )
        );
        // Deck: highest sphere top stays within 1.5 m of hull top z=58; launch plane z>=110 is clear.
        let top = aurora
            .iter()
            .map(|o| o.center[1] + o.radius)
            .fold(f32::NEG_INFINITY, f32::max);
        assert!((top - (AURORA_ORIGIN[2] + 58.0)).abs() < 1.5, "{top}");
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

    const R: f32 = 4.0;

    fn at(hull: Hull, x: f32, y: f32, z: f32) -> Vec3 {
        hull_data(hull).to_server(Vec3::new(x, y, z))
    }

    /// Local-axis normal of a contact.
    fn local_normal(hull: Hull, c: &HullContact) -> Vec3 {
        let d = hull_data(hull);
        let ue = Vec3::new(-c.normal.z, c.normal.x, c.normal.y);
        Vec3::new(
            ue.x * d.cos + ue.y * d.sin,
            -ue.x * d.sin + ue.y * d.cos,
            ue.z,
        )
    }

    #[test]
    fn hull_boxes_are_valid_bounded_and_not_giant() {
        for (hull, env) in [
            (
                Hull::Aurora,
                [-1400.0, -330.0, -160.0, 1400.0, 330.0, 200.0],
            ),
            (
                Hull::Bastion,
                [-1470.0, -250.0, -150.0, 1400.0, 250.0, 300.0],
            ),
        ] {
            let boxes = hull_boxes(hull);
            assert!(boxes.len() > 100);
            for b in boxes {
                assert!((0..3).all(|i| b[i] < b[i + 3]), "{hull:?} {b:?}");
                assert!(
                    (0..3).all(|i| b[i] >= env[i] - 0.01 && b[i + 3] <= env[i + 3] + 0.01),
                    "{hull:?} {b:?}"
                );
                assert!(
                    b[3] - b[0] <= 520.0 && b[4] - b[1] <= 640.0,
                    "{hull:?} {b:?}"
                );
            }
        }
    }

    #[test]
    fn broadside_hits_the_aurora_flank_with_an_outward_normal() {
        let from = at(Hull::Aurora, 500.0, 600.0, -20.0);
        let to = at(Hull::Aurora, 500.0, -50.0, -20.0);
        let c = sweep_hulls(from, to, R).expect("flank hit");
        let n = local_normal(Hull::Aurora, &c);
        assert!(n.distance(Vec3::Y) < 1e-4, "{n}");
        assert!(c.t > 0.5 && c.t < 0.7, "{}", c.t);
    }

    #[test]
    fn bridge_deck_gap_passes_but_bridge_face_hits() {
        let (y, z) = (-150.0, 67.0);
        let gap = sweep_hulls(
            at(Hull::Aurora, -1300.0, y, z),
            at(Hull::Aurora, -300.0, y, z),
            R,
        );
        assert!(gap.is_none(), "{gap:?}");
        let (from, to) = (
            at(Hull::Aurora, -1300.0, y, 85.0),
            at(Hull::Aurora, -300.0, y, 85.0),
        );
        let hit = sweep_hulls(from, to, R).expect("bridge hit");
        assert!(local_normal(Hull::Aurora, &hit).distance(-Vec3::X) < 1e-4);
    }

    #[test]
    fn hangar_floor_roof_walls_and_divider_block_but_both_exits_are_open() {
        let a = Hull::Aurora;
        for bay_x in [-465.0, -795.0] {
            let inside = at(a, bay_x, -220.0, -19.0);
            let cases = [
                (inside, at(a, bay_x, -220.0, 200.0), -Vec3::Z),
                (inside, at(a, bay_x, -220.0, -200.0), Vec3::Z),
                (
                    at(a, bay_x, -100.0, 300.0),
                    at(a, bay_x, -100.0, 0.0),
                    Vec3::Z,
                ),
                (at(a, bay_x, -220.0, -300.0), inside, -Vec3::Z),
                (inside, at(a, bay_x, -100.0, -19.0), -Vec3::Y),
                (inside, at(a, bay_x + 200.0, -220.0, -19.0), -Vec3::X),
                (inside, at(a, bay_x - 200.0, -220.0, -19.0), Vec3::X),
            ];
            for (from, to, want) in cases {
                let hit = sweep_hulls(from, to, R).expect("wall hit");
                assert!(
                    local_normal(a, &hit).distance(want) < 1e-4,
                    "{bay_x} {want}"
                );
            }
            // Lateral exit toward -Y is completely open past y = -350.
            assert!(
                sweep_hulls(inside, at(a, bay_x, -600.0, -19.0), R).is_none(),
                "bay {bay_x} exit blocked"
            );
        }
        // Solid 80 m divider between Bay 01 (-590) and Bay 02 (-670) blocks flights between bays
        // and from outside the flank.
        let across = sweep_hulls(
            at(a, -465.0, -220.0, -19.0),
            at(a, -795.0, -220.0, -19.0),
            R,
        )
        .expect("divider blocks bay-to-bay");
        assert!(local_normal(a, &across).distance(Vec3::X) < 1e-4);
        let divider_flank = sweep_hulls(
            at(a, -630.0, -400.0, -19.0),
            at(a, -630.0, -200.0, -19.0),
            R,
        )
        .expect("divider flank is solid");
        assert!(local_normal(a, &divider_flank).distance(-Vec3::Y) < 1e-4);
        // Old dorsal deck hangar box is removed: space above deck is open and deck is sealed.
        for (x, y, z) in [
            (0.0, -100.0, 100.0),
            (-145.0, -100.0, 100.0),
            (0.0, -160.0, 100.0),
            (0.0, -40.0, 100.0),
            (0.0, -100.0, 147.0),
        ] {
            let p = at(a, x, y, z);
            assert!(
                sweep_hulls(p, p, R).is_none(),
                "old dorsal hangar box still present at ({x},{y},{z})"
            );
        }
        let deck = sweep_hulls(at(a, 0.0, -100.0, 150.0), at(a, 0.0, -100.0, 20.0), R)
            .expect("dorsal deck sealed");
        assert!(local_normal(a, &deck).distance(Vec3::Z) < 1e-4);
    }

    #[test]
    fn every_human_spawn_exits_laterally_with_camera_margin() {
        let margin = 6.0;
        let clear_x = aurora_hangar_clear_x();
        assert_eq!(aurora_launch_direction(), [-1.0, 0.0, 0.0]);
        assert!((clear_x - aurora_to_server([0.0, -350.0, 0.0]).x).abs() < 1e-4);
        for n in 0..256 {
            let start = hull_data(Hull::Aurora).to_local(human_spawn(n));
            let end = Vec3::new(start.x, -1400.0, start.z);
            let hit = sweep_hulls(
                hull_data(Hull::Aurora).to_server(start),
                hull_data(Hull::Aurora).to_server(end),
                R + margin,
            );
            assert!(hit.is_none(), "spawn {n} blocked: {hit:?}");
            // Past y = -350 in server -X is strictly below aurora_hangar_clear_x().
            let past_mouth = hull_data(Hull::Aurora).to_server(Vec3::new(start.x, -360.0, start.z));
            assert!(past_mouth.x < clear_x, "spawn {n} clear_x");
        }
    }

    #[test]
    fn fast_ships_cannot_tunnel_thin_walls() {
        let a = Hull::Aurora;
        let hit = sweep_hulls(at(a, -465.0, -400.0, -19.0), at(a, -465.0, 100.0, -19.0), R);
        assert!(hit.is_some());
        let side = sweep_hulls(
            at(a, -465.0, -220.0, -19.0),
            at(a, -795.0, -220.0, -19.0),
            R,
        );
        assert!(local_normal(a, &side.expect("divider wall")).distance(Vec3::X) < 1e-4);
    }

    #[test]
    fn separation_ejects_from_inside_and_is_stable_outside() {
        let a = Hull::Aurora;
        for inside in [at(a, -630.0, -220.0, -19.0), at(a, -800.0, -150.0, 80.0)] {
            let out = separate_from_hulls(inside, R);
            assert!(sweep_hulls(out, out, R).is_none(), "{inside}");
            assert_eq!(separate_from_hulls(out, R), out);
        }
    }

    #[test]
    fn deep_penetration_exits_along_the_shortest_axis_without_oscillating() {
        let a = Hull::Aurora;
        // Buried mid-hull and across slab seams (z 17.6, 55.7 / y +-158.25 / x segment edges).
        for (x, y, z) in [
            (500.0, 0.0, -20.0),
            (500.0, 0.0, 17.6),
            (-100.0, -100.0, 30.0),
            (140.0, -158.25, 40.0),
            (-900.0, 100.0, 55.5),
        ] {
            let inside = at(a, x, y, z);
            assert!(hull_penetration(inside.to_array(), R) > 0.0);
            let out = separate_from_hulls(inside, R);
            assert!(sweep_hulls(out, out, R).is_none(), "{inside}");
            assert_eq!(separate_from_hulls(out, R), out);
        }
    }

    #[test]
    fn exported_v8_has_no_sunken_dock_or_gantry_beyond_the_hangar() {
        let a = Hull::Aurora;
        // Former dock pit and gantry/catwalk volumes are open deck-level space; the deck is solid.
        for (x, y, z) in [
            (300.0, -100.0, 70.0),
            (320.0, -60.0, 80.0),
            (370.0, -100.0, 75.0),
        ] {
            let p = at(a, x, y, z);
            assert!(sweep_hulls(p, p, R).is_none(), "({x},{y},{z})");
        }
        let (from, to) = (at(a, 300.0, -100.0, 140.0), at(a, 300.0, -100.0, 20.0));
        let hit = sweep_hulls(from, to, R).expect("deck is solid");
        assert!(local_normal(a, &hit).distance(Vec3::Z) < 1e-4);
        assert!(hit.t > 0.5 && hit.t < 0.7, "{}", hit.t);
    }

    #[test]
    fn skimming_the_flank_reports_no_end_face_normal() {
        let a = Hull::Aurora;
        let (from, to) = (at(a, -700.0, 283.0, -20.0), at(a, -900.0, 283.0, -20.0));
        let hit = sweep_hulls(from, to, R).expect("graze");
        let n = local_normal(a, &hit);
        assert!(n.x.abs() < 1e-4, "seam produced an end-face normal {n}");
    }

    #[test]
    fn sphere_proxies_are_not_used_for_hull_flight() {
        let p = at(Hull::Aurora, 1200.0, 100.0, -130.0);
        assert!(clearance(p, &carriers_obstacles()) < 0.0);
        assert!(sweep_hulls(p, p, R).is_none());
    }
    #[test]
    fn every_spawn_slot_is_in_the_hangar_zone_with_a_clear_launch_ray() {
        for (team, slots) in [(1u8, 256usize), (2, 156)] {
            let dir = Vec3::from(launch_direction(team));
            for slot in 0..slots {
                let spawn = carrier_spawn(team, slot);
                assert!(is_in_hangar_zone(spawn), "team {team} slot {slot}");
                let end = (Vec3::from(spawn) + dir * 200.0).to_array();
                assert!(
                    raycast_hulls(spawn, end).is_none(),
                    "team {team} slot {slot}"
                );
            }
        }
    }

    #[test]
    fn hangar_zone_covers_inner_surfaces_but_not_the_outer_hull() {
        let a = Hull::Aurora;
        for bay_x in [-465.0, -795.0] {
            let inside = at(a, bay_x, -220.0, -19.0);
            for to in [
                at(a, bay_x - 200.0, -220.0, -19.0),
                at(a, bay_x + 200.0, -220.0, -19.0),
                at(a, bay_x, 0.0, -19.0),
                at(a, bay_x, -220.0, 200.0),
                at(a, bay_x, -220.0, -200.0),
            ] {
                let hit = raycast_hulls(inside.to_array(), to.to_array()).expect("hangar surface");
                assert_eq!(hit.hull, a);
                let at_hit = inside + (to - inside) * hit.t;
                assert!(is_in_hangar_zone(at_hit.to_array()), "{bay_x} {at_hit}");
            }
        }
        // Solid 80 m divider between the two bays is outside the hangar zone.
        assert!(!is_in_hangar_zone(at(a, -630.0, -220.0, -19.0).to_array()));
        assert!(!is_in_hangar_zone(at(a, -630.0, -300.0, -19.0).to_array()));
        for (hull, from, to) in [
            (a, [300.0, 0.0, 300.0], [300.0, 0.0, -100.0]),
            (a, [-465.0, -100.0, 300.0], [-465.0, -100.0, -100.0]),
            (a, [-795.0, -100.0, 300.0], [-795.0, -100.0, -100.0]),
            (a, [-630.0, -400.0, -19.0], [-630.0, -100.0, -19.0]),
            (a, [1500.0, 0.0, -20.0], [0.0, 0.0, -20.0]),
            (a, [-1500.0, 0.0, -20.0], [0.0, 0.0, -20.0]),
            (Hull::Bastion, [0.0, 0.0, 400.0], [0.0, 0.0, -100.0]),
            (Hull::Bastion, [1500.0, 0.0, 0.0], [0.0, 0.0, 0.0]),
            (Hull::Bastion, [-1500.0, 0.0, 0.0], [0.0, 0.0, 0.0]),
        ] {
            let (f, t) = (
                at(hull, from[0], from[1], from[2]),
                at(hull, to[0], to[1], to[2]),
            );
            let hit = raycast_hulls(f.to_array(), t.to_array())
                .unwrap_or_else(|| panic!("outer hull {hull:?} {from:?}"));
            assert_eq!(hit.hull, hull);
            assert!(
                !is_in_hangar_zone((f + (t - f) * hit.t).to_array()),
                "{hull:?} {from:?}"
            );
        }
    }

    #[test]
    fn zero_radius_ray_keeps_exact_normals_on_hangar_bay_surfaces() {
        let a = Hull::Aurora;
        for bay_x in [-465.0, -795.0] {
            let from = at(a, bay_x, -220.0, -19.0);
            // Local normals of the aft wall, fore wall, rear wall (y = -170), floor (z = -50), roof (z = 12).
            for (to, expected) in [
                ((bay_x - 200.0, -220.0, -19.0), Vec3::X),
                ((bay_x + 200.0, -220.0, -19.0), -Vec3::X),
                ((bay_x, 0.0, -19.0), -Vec3::Y),
                ((bay_x, -220.0, -200.0), Vec3::Z),
                ((bay_x, -220.0, 200.0), -Vec3::Z),
            ] {
                let to = at(a, to.0, to.1, to.2);
                let hit = raycast_hulls(from.to_array(), to.to_array()).expect("bay surface");
                assert!(
                    local_normal(a, &hit).distance(expected) < 1e-4,
                    "{bay_x} {expected}"
                );
            }
        }
    }

    #[test]
    fn aurora_rearm_points_are_clear_outside_mouths_and_within_180m_of_anchors() {
        assert_eq!(carrier_rearm_point(1), aurora_rearm_point(0));
        let clear_x = aurora_hangar_clear_x();
        for slot in [0u32, 1, 2, 3] {
            let rearm = aurora_rearm_point(slot);
            let anchor = human_spawn(slot & 1);
            assert!(rearm[0] < clear_x, "slot {slot} not past clear_x");
            assert_eq!(
                hull_penetration(rearm, 30.0),
                0.0,
                "slot {slot} rearm penetrates hull at probe radius"
            );
            assert!(
                Vec3::from(rearm).distance(anchor) < 180.0,
                "slot {slot} rearm beyond 180 m of anchor"
            );
            assert!(is_in_team_resupply_zone(1, Vec3::from(rearm), 180.0));
        }
        assert_ne!(aurora_rearm_point(0), aurora_rearm_point(1));
        // Divider midpoint outside mouth must not be in the resupply zone.
        let divider_outside = aurora_to_server([-630.0, -360.0, -19.0]);
        assert!(!is_in_team_resupply_zone(1, divider_outside, 180.0));
    }

    #[test]
    fn landed_pads_rest_on_floor_clear_of_hull_and_launch_cleanly() {
        for (team, count) in [(1u8, 32u32), (2u8, 24u32)] {
            let hull = hull_of_team(team);
            let data = hull_data(hull);
            let launch_dir = Vec3::from(launch_direction(team));
            let expected_floor_z = match hull {
                Hull::Aurora => AURORA_HANGAR_Z.0 as f32,
                Hull::Bastion => bastion_floor_and_ceil_z().0,
            };
            let pads: Vec<Vec3> = (0..count).map(|pid| landed_pad(team, pid)).collect();
            for (pid, &pad) in pads.iter().enumerate() {
                assert!(
                    is_in_interior_footprint(team, pad),
                    "team {team} pad {pid} outside interior footprint"
                );
                assert_eq!(
                    hull_penetration(pad.to_array(), R),
                    0.0,
                    "team {team} pad {pid} penetrates hull"
                );
                // Raycast straight down (-Y in server axes = -Z in local axes) hits floor at expected height.
                let down_end = pad - Vec3::Y * 40.0;
                let floor_hit = raycast_hulls(pad.to_array(), down_end.to_array())
                    .unwrap_or_else(|| panic!("team {team} pad {pid} has no floor below"));
                assert_eq!(floor_hit.hull, hull);
                let hit_pos = pad.lerp(down_end, floor_hit.t);
                let local_hit_z = data.to_local(hit_pos).z;
                assert!(
                    (local_hit_z - expected_floor_z).abs() < 0.1,
                    "team {team} pad {pid} floor z {local_hit_z} != {expected_floor_z}"
                );
                // Launch path out of the bay is completely clear of the hull.
                let launch_end = pad + launch_dir * 400.0;
                assert!(
                    sweep_hulls(pad, launch_end, R).is_none(),
                    "team {team} pad {pid} launch path blocked"
                );
            }
            // All distinct slots on the same team are spread >= 2*R + 4 m apart.
            for i in 0..pads.len() {
                for j in (i + 1)..pads.len() {
                    let dist = pads[i].distance(pads[j]);
                    assert!(
                        dist >= 2.0 * R + 4.0,
                        "team {team} pads {i} and {j} too close: {dist}"
                    );
                }
            }
        }
    }

    #[test]
    fn subsystem_anchors_place_19_targets_with_all_turret_banks_and_clear_rays() {
        const TURRET_PIVOT_LIFT: f32 = 7.0;
        for hull in [Hull::Aurora, Hull::Bastion] {
            let anchors = subsystem_anchors(hull);
            let origin = carrier_origin(hull);
            let data = hull_data(hull);
            let starboard = data.dir_to_server(Vec3::Y);
            let aft = data.dir_to_server(-Vec3::X);
            assert_eq!(anchors.len(), SUBSYSTEM_ANCHOR_COUNT);

            // Every outer anchor: outward ray from anchor AND from pivot (+7 m) clear >= 300 m,
            // outside hangar zones, pairwise > 20 m apart, and outer_mount_normal round-trips.
            let outer = &anchors[..OUTER_ANCHOR_COUNT];
            for (i, &(pos, normal)) in outer.iter().enumerate() {
                assert!(
                    !is_in_hangar_zone(pos.to_array()),
                    "{hull:?} outer anchor {i} inside hangar zone"
                );
                assert!(
                    raycast_hulls(pos.to_array(), (pos + normal * 300.0).to_array()).is_none(),
                    "{hull:?} outer anchor {i} outward ray blocked"
                );
                let pivot = pos + normal * TURRET_PIVOT_LIFT;
                assert!(
                    raycast_hulls(pivot.to_array(), (pivot + normal * 300.0).to_array()).is_none(),
                    "{hull:?} outer anchor {i} pivot outward ray blocked"
                );
                let found = outer_mount_normal(pos)
                    .unwrap_or_else(|| panic!("{hull:?} outer_mount_normal missed anchor {i}"));
                assert!(
                    found.distance(normal) < 1e-4,
                    "{hull:?} outer_mount_normal[{i}]={found} expected {normal}"
                );
                for (j, &(other_pos, _)) in outer.iter().enumerate().skip(i + 1) {
                    let sep = pos.distance(other_pos);
                    assert!(
                        sep > 20.0,
                        "{hull:?} outer anchors {i} and {j} too close ({sep:.1} m)"
                    );
                }
            }
            // Internal core and distant open space must not match outer_mount_normal.
            assert!(
                outer_mount_normal(anchors[ANCHOR_CORE].0).is_none(),
                "{hull:?} core must not match outer_mount_normal"
            );
            assert!(outer_mount_normal(Vec3::new(1e5, 1e5, 1e5)).is_none());

            // Shield gens: opposite mid-ship hull flanks, vertical wall, clear of hangar x-ranges.
            let shield_flanks = if hull == Hull::Aurora {
                AURORA_SHIELD_FLANKS
            } else {
                BASTION_SHIELD_FLANKS
            };
            let check_flank_wall = |lx: f32, side: f32, lz: f32, label: &str| {
                let probe_y = |z_probe: f32| {
                    let from = data.to_server(Vec3::new(lx, 3000.0 * side, z_probe));
                    let to = data.to_server(Vec3::new(lx, 0.0, z_probe));
                    let hit = raycast_hulls(from.to_array(), to.to_array())
                        .expect("flank probe must hit hull");
                    3000.0 * side * (1.0 - hit.t)
                };
                let y_mid = probe_y(lz);
                assert!(
                    (probe_y(lz + 12.0) - y_mid).abs() < 2.0
                        && (probe_y(lz - 12.0) - y_mid).abs() < 2.0,
                    "{hull:?} {label} flank not vertical around z={lz} (y_mid={y_mid})"
                );
                if hull == Hull::Aurora {
                    for &(x0, x1) in &AURORA_HANGAR_BAYS_X {
                        assert!(
                            f64::from(lx) < x0 - 100.0 || f64::from(lx) > x1 + 100.0,
                            "Aurora {label} x={lx} too close to hangar [{x0}, {x1}]"
                        );
                    }
                } else {
                    assert!(
                        f64::from(lx) < BASTION_BAY_X.0 - 100.0
                            || f64::from(lx) > BASTION_BAY_X.1 + 100.0,
                        "Bastion {label} x={lx} too close to hangar {:?}",
                        BASTION_BAY_X
                    );
                }
            };
            for (idx, (&(pos, normal), &(lx, side, lz))) in anchors[ANCHOR_SHIELDS]
                .iter()
                .zip(shield_flanks.iter())
                .enumerate()
            {
                let expected_side = if idx == 0 { 1.0 } else { -1.0 };
                assert_eq!(side, expected_side);
                let expected_normal = starboard * expected_side;
                assert!(
                    normal.y.abs() < 1e-4 && normal.distance(expected_normal) < 1e-4,
                    "{hull:?} shield gen {idx} normal {normal} expected {expected_normal}"
                );
                assert!(
                    (pos - origin).dot(expected_normal) > 100.0,
                    "{hull:?} shield gen {idx} not outboard on expected flank"
                );
                check_flank_wall(lx, side, lz, &format!("shield gen {idx}"));
            }
            // Dorsal turrets: outward +Y, above origin.
            for (idx, &(pos, normal)) in anchors[ANCHOR_DECK_TURRETS].iter().enumerate() {
                assert!(
                    normal.distance(Vec3::Y) < 1e-4,
                    "{hull:?} dorsal turret {idx} normal {normal}"
                );
                assert!(
                    pos.y > origin.y,
                    "{hull:?} dorsal turret {idx} not above origin"
                );
            }
            // Ventral turrets: outward -Y, below origin.
            for (idx, &(pos, normal)) in anchors[ANCHOR_VENTRAL_TURRETS].iter().enumerate() {
                assert!(
                    normal.distance(-Vec3::Y) < 1e-4,
                    "{hull:?} ventral {idx} normal {normal}"
                );
                assert!(pos.y < origin.y, "{hull:?} ventral {idx} not below origin");
            }
            // Flank turrets: horizontal ±lateral normal, outboard, vertical wall, clear of hangars.
            let flank_specs = if hull == Hull::Aurora {
                AURORA_FLANK_TURRETS
            } else {
                BASTION_FLANK_TURRETS
            };
            for (idx, (&(pos, normal), &(lx, side, lz))) in anchors[ANCHOR_FLANK_TURRETS]
                .iter()
                .zip(flank_specs.iter())
                .enumerate()
            {
                let expected_normal = starboard * side;
                assert!(
                    normal.y.abs() < 1e-4 && normal.distance(expected_normal) < 1e-4,
                    "{hull:?} flank turret {idx} normal {normal} expected {expected_normal}"
                );
                assert!(
                    (pos - origin).dot(expected_normal) > 100.0,
                    "{hull:?} flank turret {idx} not outboard on expected flank"
                );
                check_flank_wall(lx, side, lz, &format!("flank turret {idx}"));
            }
            // Stern turrets: aft normal, clear of engine hit spheres (> 60 m from every engine).
            for (idx, &(pos, normal)) in anchors[ANCHOR_STERN_TURRETS].iter().enumerate() {
                assert!(
                    normal.distance(aft) < 1e-4,
                    "{hull:?} stern turret {idx} normal {normal} expected {aft}"
                );
                for (e_idx, &(e_pos, _)) in anchors[ANCHOR_ENGINES].iter().enumerate() {
                    let sep = pos.distance(e_pos);
                    assert!(
                        sep > 60.0,
                        "{hull:?} stern turret {idx} too close to engine {e_idx} ({sep:.1} m)"
                    );
                }
            }
        }
    }

    #[test]
    fn legacy_asteroids_clear_carrier_hulls_and_bay_mouth_corridors() {
        let asteroids = crate::default_arena_obstacles();
        let bays = [
            (
                Hull::Aurora,
                aurora_to_server([-465.0, -350.0, -10.0]),
                hull_data(Hull::Aurora).dir_to_server(Vec3::NEG_Y),
            ),
            (
                Hull::Aurora,
                aurora_to_server([-795.0, -350.0, -10.0]),
                hull_data(Hull::Aurora).dir_to_server(Vec3::NEG_Y),
            ),
            (
                Hull::Bastion,
                bastion_to_server([310.0, 0.0, -10.0]),
                hull_data(Hull::Bastion).dir_to_server(Vec3::X),
            ),
        ];
        for (idx, a) in asteroids.iter().enumerate() {
            let center = Vec3::from(a.center);
            assert_eq!(
                separate_from_hulls(center, a.radius),
                center,
                "legacy asteroid {idx} intersects a carrier hull"
            );
            for (hull, mouth, launch_dir) in bays {
                let end = mouth + launch_dir * EXTERIOR_DOCK_RANGE;
                assert!(
                    crate::sphere_sweep_hit(
                        mouth,
                        end,
                        center,
                        a.radius + crate::DEFAULT_SHIP_RADIUS
                    )
                    .is_none(),
                    "legacy asteroid {idx} blocks {hull:?} bay mouth corridor"
                );
            }
        }
    }
}
