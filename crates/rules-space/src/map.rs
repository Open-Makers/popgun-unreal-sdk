//! Data-driven Space map (`SpaceMap`) loaded from TOML (e.g. `maps/carriers.toml`).
//!
//! Parses exact source literals, validates bounds and invariants, and builds all
//! derived collision boxes, obstacle spheres, zones, pads, spawn grids, and
//! subsystem anchors once at load time.

use glam::Vec3;
use serde::Deserialize;
use sim::Fnv1a64;

use crate::carriers::{
    EXTERIOR_DOCK_RANGE, ExteriorDockPlan, Hull, HullContact, HullData, LocalBox,
    OUTER_ANCHOR_COUNT, PAD_HEIGHT_ABOVE_FLOOR, Profile, SUBSYSTEM_ANCHOR_COUNT,
    bridge_boxes_with_params, flip_y, hull_body_with_spine, hull_sphere, quantise,
    separate_hull_pair, sweep_hull_data, tapered, ue_to_server,
};
use crate::{DEFAULT_SHIP_RADIUS, MAX_MAP_RANGE, MAX_OBSTACLES, Obstacle, sphere_sweep_hit};

const EXPECTED_SHIELD_FLANKS: usize = 2;
const EXPECTED_DECK_COLUMNS: usize = 4;
const EXPECTED_VENTRAL_COLUMNS: usize = 2;
const EXPECTED_FLANK_TURRETS: usize = 4;
const EXPECTED_STERN_TURRETS: usize = 2;
const EXPECTED_ENGINES: usize = 4;

// ---------------------------------------------------------------------------------------------
// TOML schema (strict: deny_unknown_fields everywhere, no #[serde(default)]).
// ---------------------------------------------------------------------------------------------

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSpaceMap {
    arena_radius: f32,
    anchor_lift: f32,
    spine: RawSpine,
    bridge: RawBridge,
    asteroids: Vec<RawAsteroid>,
    carriers: Vec<RawCarrier>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSpine {
    half_width: f64,
    height: f64,
    x_range: [f64; 2],
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawBridge {
    deck_x: f64,
    deck_z_offset: f64,
    taper_back: f64,
    taper_side: f64,
    tiers: Vec<[f64; 5]>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawAsteroid {
    center: [f32; 3],
    radius: f32,
}

#[derive(Deserialize)]
#[serde(tag = "hull", rename_all = "lowercase")]
enum RawCarrier {
    Aurora(RawAuroraCarrier),
    Bastion(RawBastionCarrier),
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawProfile {
    station_scale: [f64; 4],
    shoulder: f64,
    chamfer_drop: f64,
    chamfer_half_width: f64,
    deck_half_width: f64,
    stations: Vec<[f64; 5]>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSponsonMount {
    x: f64,
    z_top: f64,
    length: f64,
    skip_pos_y: bool,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSponsons {
    outboard: f64,
    inboard: f64,
    height: f64,
    taper_front: f64,
    taper_back: f64,
    taper_side: f64,
    mounts: Vec<RawSponsonMount>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSphereChain {
    x_max: i32,
    x_step: usize,
    rows_y: Vec<f32>,
    local_z: f32,
    radius: f32,
    caps: Vec<[f32; 2]>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawPadGrid {
    cols: u32,
    x_margin: f32,
    rows_y: Vec<f32>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawAuroraSpawnGrid {
    cols: u32,
    rows: u32,
    layers: u32,
    step_x: f32,
    base_y: f32,
    step_y: f32,
    base_z: f32,
    step_z: f32,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawBastionSpawnGrid {
    cols: u32,
    rows: u32,
    layers: u32,
    base_x: f32,
    step_x: f32,
    base_y: f32,
    step_y: f32,
    base_z: f32,
    step_z: f32,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSubsystems {
    shield_flanks: Vec<[f32; 3]>,
    deck_columns: Vec<[f32; 2]>,
    ventral_columns: Vec<[f32; 2]>,
    flank_turrets: Vec<[f32; 3]>,
    stern_turrets: Vec<[f32; 3]>,
    engines: Vec<[f32; 3]>,
    core_local: [f32; 3],
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawRearDeck {
    deck_x: f64,
    deck_z_offset: f64,
    x_range: [f64; 2],
    half_width: f64,
    z_below: f64,
    z_above: f64,
    taper: f64,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawNacelles {
    x_range: [f64; 2],
    half_size: f64,
    centers_yz: Vec<[f64; 2]>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawAuroraCarrier {
    team: u8,
    origin: [f32; 3],
    yaw_cos: f32,
    yaw_sin: f32,
    bridge_shift: [f64; 2],
    launch_local_dir: [f32; 3],
    recesses: Vec<[f64; 2]>,
    recess_depth: f64,
    hangar_bays_x: Vec<[f64; 2]>,
    hangar_y: [f64; 2],
    hangar_z: [f64; 2],
    hangar_slabs_x: Vec<[f32; 2]>,
    hangar_slab_y: [f32; 2],
    rearm_local_y: f32,
    rearm_local_z: f32,
    hangar_clear_local_y: f32,
    profile: RawProfile,
    sponsons: RawSponsons,
    sphere_chain: RawSphereChain,
    pad_grid: RawPadGrid,
    spawn_grid: RawAuroraSpawnGrid,
    subsystems: RawSubsystems,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawBastionCarrier {
    team: u8,
    origin: [f32; 3],
    yaw_cos: f32,
    yaw_sin: f32,
    bridge_shift: [f64; 2],
    launch_local_dir: [f32; 3],
    bay_x: [f64; 2],
    bay_depth: f64,
    bay_z_fracs: [f64; 2],
    hangar_zone_min: [f32; 3],
    hangar_zone_max: [f32; 3],
    hangar_slab_x: [f32; 2],
    hangar_slab_y: [f32; 2],
    bay_mouth_y: f32,
    rearm_launch_dist: f32,
    profile: RawProfile,
    rear_deck: RawRearDeck,
    nacelles: RawNacelles,
    sphere_chain: RawSphereChain,
    pad_grid: RawPadGrid,
    spawn_grid: RawBastionSpawnGrid,
    subsystems: RawSubsystems,
}

// ---------------------------------------------------------------------------------------------
// Built SpaceMap runtime representation.
// ---------------------------------------------------------------------------------------------

#[derive(Clone, Debug)]
struct AuroraZones {
    hangar_bays_x: [[f64; 2]; 2],
    hangar_y: [f64; 2],
    hangar_z: [f64; 2],
    slabs_x: [[f32; 2]; 2],
    slab_y: [f32; 2],
    pad_cols: u32,
    pad_x_margin: f32,
    pad_rows_y: Vec<f32>,
    spawn_cols: u32,
    spawn_rows: u32,
    spawn_layers: u32,
    spawn_step_x: f32,
    spawn_base_y: f32,
    spawn_step_y: f32,
    spawn_base_z: f32,
    spawn_step_z: f32,
    rearm_local_y: f32,
    rearm_local_z: f32,
    hangar_clear_x: f32,
}

#[derive(Clone, Debug)]
struct BastionZones {
    hangar_zone_min: [f32; 3],
    hangar_zone_max: [f32; 3],
    slab_x: [f32; 2],
    slab_y: [f32; 2],
    floor_z: f32,
    ceil_z: f32,
    bay_mouth_y: f32,
    pad_cols: u32,
    pad_x_margin: f32,
    pad_rows_y: Vec<f32>,
    spawn_cols: u32,
    spawn_rows: u32,
    spawn_layers: u32,
    spawn_base_x: f32,
    spawn_step_x: f32,
    spawn_base_y: f32,
    spawn_step_y: f32,
    spawn_base_z: f32,
    spawn_step_z: f32,
    rearm_launch_dist: f32,
}

/// Complete, immutable, data-driven carriers map built once from TOML.
#[derive(Clone, Debug)]
pub struct SpaceMap {
    arena_radius: f32,
    anchor_lift: f32,
    /// `[0]` = Aurora (team 1), `[1]` = Bastion (team 2).
    hulls: [HullData; 2],
    aurora_team: u8,
    bastion_team: u8,
    asteroids: Vec<Obstacle>,
    obstacles: Vec<Obstacle>,
    aurora_zones: AuroraZones,
    bastion_zones: BastionZones,
    launch_dirs: [[f32; 3]; 2],
    subsystem_anchors: [[(Vec3, Vec3); SUBSYSTEM_ANCHOR_COUNT]; 2],
    content_hash: u64,
}

impl PartialEq for SpaceMap {
    fn eq(&self, other: &Self) -> bool {
        std::ptr::eq(self, other) || self.content_hash == other.content_hash
    }
}

fn check_finite_f32(name: &str, v: f32) -> Result<(), String> {
    if !v.is_finite() {
        return Err(format!("{name} must be finite (got {v})"));
    }
    Ok(())
}

fn check_finite_f64(name: &str, v: f64) -> Result<(), String> {
    if !v.is_finite() {
        return Err(format!("{name} must be finite (got {v})"));
    }
    Ok(())
}

fn check_pos_f32(name: &str, v: f32) -> Result<(), String> {
    if !v.is_finite() || v <= 0.0 {
        return Err(format!("{name} must be finite and > 0 (got {v})"));
    }
    Ok(())
}

fn check_pos_f64(name: &str, v: f64) -> Result<(), String> {
    if !v.is_finite() || v <= 0.0 {
        return Err(format!("{name} must be finite and > 0 (got {v})"));
    }
    Ok(())
}

fn check_range_f64(name: &str, r: [f64; 2]) -> Result<(), String> {
    check_finite_f64(name, r[0])?;
    check_finite_f64(name, r[1])?;
    if r[0] >= r[1] {
        return Err(format!("{name} must satisfy min < max (got {r:?})"));
    }
    Ok(())
}

fn check_range_f32(name: &str, r: [f32; 2]) -> Result<(), String> {
    check_finite_f32(name, r[0])?;
    check_finite_f32(name, r[1])?;
    if r[0] >= r[1] {
        return Err(format!("{name} must satisfy min < max (got {r:?})"));
    }
    Ok(())
}

fn local_to_server(origin: [f32; 3], cos: f32, sin: f32, local: [f32; 3]) -> Vec3 {
    ue_to_server([
        origin[0] + local[0] * cos - local[1] * sin,
        origin[1] + local[0] * sin + local[1] * cos,
        origin[2] + local[2],
    ])
}

fn validate_raw_profile(prefix: &str, p: &RawProfile) -> Result<(), String> {
    if p.stations.len() < 2 {
        return Err(format!("{prefix}.stations must have at least 2 stations"));
    }
    for (i, &s) in p.station_scale.iter().enumerate() {
        check_pos_f64(&format!("{prefix}.station_scale[{i}]"), s)?;
    }
    check_finite_f64(&format!("{prefix}.shoulder"), p.shoulder)?;
    check_finite_f64(&format!("{prefix}.chamfer_drop"), p.chamfer_drop)?;
    check_pos_f64(
        &format!("{prefix}.chamfer_half_width"),
        p.chamfer_half_width,
    )?;
    check_pos_f64(&format!("{prefix}.deck_half_width"), p.deck_half_width)?;
    let mut prev_x = f64::NEG_INFINITY;
    for (i, st) in p.stations.iter().enumerate() {
        for (j, &v) in st.iter().enumerate() {
            check_finite_f64(&format!("{prefix}.stations[{i}][{j}]"), v)?;
        }
        if st[0] <= prev_x {
            return Err(format!(
                "{prefix}.stations[{i}][0] must be strictly ascending"
            ));
        }
        prev_x = st[0];
    }
    Ok(())
}

fn build_profile(p: &RawProfile) -> Profile {
    let sc = p.station_scale;
    Profile {
        stations: p
            .stations
            .iter()
            .map(|s| [s[0], s[1] * sc[0], s[2] * sc[1], s[3] * sc[2], s[4] * sc[3]])
            .collect(),
        shoulder: p.shoulder,
        chamfer_drop: p.chamfer_drop,
        chamfer_half_width: p.chamfer_half_width,
        deck_half_width: p.deck_half_width,
    }
}

fn validate_raw_sphere_chain(prefix: &str, c: &RawSphereChain) -> Result<(), String> {
    if c.x_max < 0 {
        return Err(format!("{prefix}.x_max must be >= 0 (got {})", c.x_max));
    }
    if c.x_step == 0 {
        return Err(format!("{prefix}.x_step must be > 0"));
    }
    if c.rows_y.is_empty() {
        return Err(format!("{prefix}.rows_y must be non-empty"));
    }
    for (i, &y) in c.rows_y.iter().enumerate() {
        check_finite_f32(&format!("{prefix}.rows_y[{i}]"), y)?;
    }
    check_finite_f32(&format!("{prefix}.local_z"), c.local_z)?;
    check_pos_f32(&format!("{prefix}.radius"), c.radius)?;
    for (i, &[x, r]) in c.caps.iter().enumerate() {
        check_finite_f32(&format!("{prefix}.caps[{i}][0]"), x)?;
        check_pos_f32(&format!("{prefix}.caps[{i}][1]"), r)?;
    }
    Ok(())
}

fn validate_raw_pad_grid(prefix: &str, g: &RawPadGrid) -> Result<(), String> {
    if g.cols < 2 {
        return Err(format!("{prefix}.cols must be >= 2 (got {})", g.cols));
    }
    check_finite_f32(&format!("{prefix}.x_margin"), g.x_margin)?;
    if g.rows_y.is_empty() {
        return Err(format!("{prefix}.rows_y must be non-empty"));
    }
    for (i, &y) in g.rows_y.iter().enumerate() {
        check_finite_f32(&format!("{prefix}.rows_y[{i}]"), y)?;
    }
    Ok(())
}

fn validate_raw_subsystems(prefix: &str, s: &RawSubsystems) -> Result<(), String> {
    if s.shield_flanks.len() != EXPECTED_SHIELD_FLANKS {
        return Err(format!(
            "{prefix}.shield_flanks must have {EXPECTED_SHIELD_FLANKS} entries (got {})",
            s.shield_flanks.len()
        ));
    }
    if s.deck_columns.len() != EXPECTED_DECK_COLUMNS {
        return Err(format!(
            "{prefix}.deck_columns must have {EXPECTED_DECK_COLUMNS} entries (got {})",
            s.deck_columns.len()
        ));
    }
    if s.ventral_columns.len() != EXPECTED_VENTRAL_COLUMNS {
        return Err(format!(
            "{prefix}.ventral_columns must have {EXPECTED_VENTRAL_COLUMNS} entries (got {})",
            s.ventral_columns.len()
        ));
    }
    if s.flank_turrets.len() != EXPECTED_FLANK_TURRETS {
        return Err(format!(
            "{prefix}.flank_turrets must have {EXPECTED_FLANK_TURRETS} entries (got {})",
            s.flank_turrets.len()
        ));
    }
    if s.stern_turrets.len() != EXPECTED_STERN_TURRETS {
        return Err(format!(
            "{prefix}.stern_turrets must have {EXPECTED_STERN_TURRETS} entries (got {})",
            s.stern_turrets.len()
        ));
    }
    if s.engines.len() != EXPECTED_ENGINES {
        return Err(format!(
            "{prefix}.engines must have {EXPECTED_ENGINES} entries (got {})",
            s.engines.len()
        ));
    }
    for (i, v) in s.shield_flanks.iter().enumerate() {
        for (j, &c) in v.iter().enumerate() {
            check_finite_f32(&format!("{prefix}.shield_flanks[{i}][{j}]"), c)?;
        }
    }
    for (i, v) in s.deck_columns.iter().enumerate() {
        for (j, &c) in v.iter().enumerate() {
            check_finite_f32(&format!("{prefix}.deck_columns[{i}][{j}]"), c)?;
        }
    }
    for (i, v) in s.ventral_columns.iter().enumerate() {
        for (j, &c) in v.iter().enumerate() {
            check_finite_f32(&format!("{prefix}.ventral_columns[{i}][{j}]"), c)?;
        }
    }
    for (i, v) in s.flank_turrets.iter().enumerate() {
        for (j, &c) in v.iter().enumerate() {
            check_finite_f32(&format!("{prefix}.flank_turrets[{i}][{j}]"), c)?;
        }
    }
    for (i, v) in s.stern_turrets.iter().enumerate() {
        for (j, &c) in v.iter().enumerate() {
            check_finite_f32(&format!("{prefix}.stern_turrets[{i}][{j}]"), c)?;
        }
    }
    for (i, v) in s.engines.iter().enumerate() {
        for (j, &c) in v.iter().enumerate() {
            check_finite_f32(&format!("{prefix}.engines[{i}][{j}]"), c)?;
        }
    }
    for (j, &c) in s.core_local.iter().enumerate() {
        check_finite_f32(&format!("{prefix}.core_local[{j}]"), c)?;
    }
    Ok(())
}

fn validate_yaw(prefix: &str, cos: f32, sin: f32) -> Result<(), String> {
    check_finite_f32(&format!("{prefix}.yaw_cos"), cos)?;
    check_finite_f32(&format!("{prefix}.yaw_sin"), sin)?;
    let norm2 = cos * cos + sin * sin;
    if (norm2 - 1.0).abs() > 1e-3 {
        return Err(format!(
            "{prefix}.yaw_cos/yaw_sin must be unit-length (cos^2 + sin^2 = {norm2})"
        ));
    }
    Ok(())
}

fn validate_origin(prefix: &str, origin: [f32; 3]) -> Result<(), String> {
    for (i, &c) in origin.iter().enumerate() {
        check_finite_f32(&format!("{prefix}.origin[{i}]"), c)?;
    }
    Ok(())
}

fn validate_launch_dir(prefix: &str, dir: [f32; 3]) -> Result<(), String> {
    for (i, &c) in dir.iter().enumerate() {
        check_finite_f32(&format!("{prefix}.launch_local_dir[{i}]"), c)?;
    }
    if Vec3::from(dir).length_squared() <= 1e-12 {
        return Err(format!("{prefix}.launch_local_dir must be non-zero"));
    }
    Ok(())
}

fn build_aurora_boxes(
    aurora: &RawAuroraCarrier,
    spine: &RawSpine,
    bridge: &RawBridge,
    tiers: &[(f64, f64, f64, f64, f64)],
) -> Vec<[f64; 6]> {
    let p = build_profile(&aurora.profile);
    let mut cuts = Vec::new();
    let mut forced = vec![spine.x_range[0], spine.x_range[1]];
    for &[xa, xb] in &aurora.recesses {
        let s = p.at((xa + xb) / 2.0);
        let (w, ht, hb, zc) = (s[0], s[1], s[2], s[3]);
        cuts.push([
            xa,
            w - aurora.recess_depth,
            zc - 0.38 * hb,
            xb,
            1000.0,
            zc + ht * p.shoulder - 6.0,
        ]);
        forced.extend([xa, xb]);
    }
    for &[xa, xb] in &aurora.hangar_bays_x {
        cuts.push([
            xa,
            aurora.hangar_y[0],
            aurora.hangar_z[0],
            xb,
            aurora.hangar_y[1],
            aurora.hangar_z[1],
        ]);
        forced.extend([xa, xb]);
    }
    let mut boxes = hull_body_with_spine(
        &p,
        &forced,
        &cuts,
        (spine.x_range[0], spine.x_range[1]),
        spine.half_width,
        spine.height,
    );
    boxes.extend(bridge_boxes_with_params(
        &p,
        aurora.bridge_shift,
        bridge.deck_x,
        bridge.deck_z_offset,
        bridge.taper_back,
        bridge.taper_side,
        tiers,
    ));
    let sp = &aurora.sponsons;
    for sd in [-1.0_f64, 1.0_f64] {
        for m in &sp.mounts {
            if sd > 0.0 && m.skip_pos_y {
                continue;
            }
            let wd = p.at(m.x)[0];
            let (y0, y1, lo, hi) = if sd < 0.0 {
                (-wd - sp.outboard, -wd + sp.inboard, sp.taper_side, 0.0)
            } else {
                (wd - sp.inboard, wd + sp.outboard, 0.0, sp.taper_side)
            };
            let b = [
                m.x - m.length / 2.0,
                y0,
                m.z_top - sp.height,
                m.x + m.length / 2.0,
                y1,
                m.z_top,
            ];
            boxes.extend(tapered(b, sp.taper_front, sp.taper_back, lo, hi).map(flip_y));
        }
    }
    boxes
}

fn bastion_bay_cut_from(bastion: &RawBastionCarrier, p: &Profile) -> [f64; 6] {
    let xm = (bastion.bay_x[0] + bastion.bay_x[1]) / 2.0;
    let s = p.at(xm);
    let (w, ht, hb, zc) = (s[0], s[1], s[2], s[3]);
    let r4 = zc + ht * p.shoulder - 8.0;
    let r5 = zc - 0.38 * hb;
    [
        bastion.bay_x[0],
        -1000.0,
        r4 + (r5 - r4) * bastion.bay_z_fracs[0],
        bastion.bay_x[1],
        -(w - bastion.bay_depth),
        r4 + (r5 - r4) * bastion.bay_z_fracs[1],
    ]
}

fn build_bastion_boxes(
    bastion: &RawBastionCarrier,
    spine: &RawSpine,
    bridge: &RawBridge,
    tiers: &[(f64, f64, f64, f64, f64)],
) -> (Vec<[f64; 6]>, (f32, f32)) {
    let p = build_profile(&bastion.profile);
    let forced = [
        spine.x_range[0],
        spine.x_range[1],
        bastion.bay_x[0],
        bastion.bay_x[1],
    ];
    let bay = bastion_bay_cut_from(bastion, &p);
    let floor_and_ceil = (quantise(bay[2]) as f32, quantise(bay[5]) as f32);
    let mut boxes = hull_body_with_spine(
        &p,
        &forced,
        &[bay],
        (spine.x_range[0], spine.x_range[1]),
        spine.half_width,
        spine.height,
    );
    boxes.extend(bridge_boxes_with_params(
        &p,
        bastion.bridge_shift,
        bridge.deck_x,
        bridge.deck_z_offset,
        bridge.taper_back,
        bridge.taper_side,
        tiers,
    ));
    let rd = &bastion.rear_deck;
    let zt = p.deck_z(rd.deck_x) + rd.deck_z_offset;
    boxes.extend(tapered(
        [
            rd.x_range[0],
            -rd.half_width,
            zt - rd.z_below,
            rd.x_range[1],
            rd.half_width,
            zt + rd.z_above,
        ],
        rd.taper,
        rd.taper,
        rd.taper,
        rd.taper,
    ));
    let nac = &bastion.nacelles;
    for &[y, z] in &nac.centers_yz {
        boxes.push([
            nac.x_range[0],
            y - nac.half_size,
            z - nac.half_size,
            nac.x_range[1],
            y + nac.half_size,
            z + nac.half_size,
        ]);
    }
    (boxes, floor_and_ceil)
}

fn push_sphere_chain(
    out: &mut Vec<Obstacle>,
    origin: [f32; 3],
    cos: f32,
    sin: f32,
    chain: &RawSphereChain,
) {
    for x in (-chain.x_max..=chain.x_max).step_by(chain.x_step) {
        for &y in &chain.rows_y {
            let center = local_to_server(origin, cos, sin, [x as f32, y, chain.local_z]);
            out.push(hull_sphere(center, chain.radius));
        }
    }
    for &[x, radius] in &chain.caps {
        let center = local_to_server(origin, cos, sin, [x, 0.0, chain.local_z]);
        out.push(hull_sphere(center, radius));
    }
}

fn raycast_pair(hulls: &[HullData; 2], from: Vec3, to: Vec3) -> Option<HullContact> {
    [(Hull::Aurora, &hulls[0]), (Hull::Bastion, &hulls[1])]
        .into_iter()
        .filter_map(|(kind, data)| sweep_hull_data(data, kind, from, to, 0.0))
        .min_by(|a, b| {
            (a.t, a.depth)
                .partial_cmp(&(b.t, b.depth))
                .unwrap_or(std::cmp::Ordering::Equal)
        })
}

fn build_subsystem_anchors(
    hulls: &[HullData; 2],
    hull_idx: usize,
    sub: &RawSubsystems,
    anchor_lift: f32,
) -> [(Vec3, Vec3); SUBSYSTEM_ANCHOR_COUNT] {
    let data = &hulls[hull_idx];
    let up = data.dir_to_server(Vec3::Z);
    let down = data.dir_to_server(-Vec3::Z);
    let aft = data.dir_to_server(-Vec3::X);
    let flank_anchor = |[x, side, z]: [f32; 3]| {
        let (outer, inner) = (3000.0 * side, 0.0);
        let from = data.to_server(Vec3::new(x, outer, z));
        let to = data.to_server(Vec3::new(x, inner, z));
        let surface = raycast_pair(hulls, from, to).map_or(0.0, |c| outer + (inner - outer) * c.t);
        let normal = data.dir_to_server(Vec3::new(0.0, side, 0.0));
        (
            data.to_server(Vec3::new(x, surface + side * anchor_lift, z)),
            normal,
        )
    };
    let shields = [
        flank_anchor(sub.shield_flanks[0]),
        flank_anchor(sub.shield_flanks[1]),
    ];
    let deck_anchor = |[x, y]: [f32; 2]| {
        let (top, bottom) = (3000.0, -3000.0);
        let from = data.to_server(Vec3::new(x, y, top));
        let to = data.to_server(Vec3::new(x, y, bottom));
        let surface = raycast_pair(hulls, from, to).map_or(0.0, |c| top + (bottom - top) * c.t);
        (data.to_server(Vec3::new(x, y, surface + anchor_lift)), up)
    };
    let deck = [
        deck_anchor(sub.deck_columns[0]),
        deck_anchor(sub.deck_columns[1]),
        deck_anchor(sub.deck_columns[2]),
        deck_anchor(sub.deck_columns[3]),
    ];
    let ventral_anchor = |[x, y]: [f32; 2]| {
        let (bottom, top) = (-3000.0, 3000.0);
        let from = data.to_server(Vec3::new(x, y, bottom));
        let to = data.to_server(Vec3::new(x, y, top));
        let surface = raycast_pair(hulls, from, to).map_or(0.0, |c| bottom + (top - bottom) * c.t);
        (data.to_server(Vec3::new(x, y, surface - anchor_lift)), down)
    };
    let ventral = [
        ventral_anchor(sub.ventral_columns[0]),
        ventral_anchor(sub.ventral_columns[1]),
    ];
    let flanks = [
        flank_anchor(sub.flank_turrets[0]),
        flank_anchor(sub.flank_turrets[1]),
        flank_anchor(sub.flank_turrets[2]),
        flank_anchor(sub.flank_turrets[3]),
    ];
    let stern = [
        (data.to_server(Vec3::from(sub.stern_turrets[0])), aft),
        (data.to_server(Vec3::from(sub.stern_turrets[1])), aft),
    ];
    let engines = [
        (data.to_server(Vec3::from(sub.engines[0])), aft),
        (data.to_server(Vec3::from(sub.engines[1])), aft),
        (data.to_server(Vec3::from(sub.engines[2])), aft),
        (data.to_server(Vec3::from(sub.engines[3])), aft),
    ];
    let core = (data.to_server(Vec3::from(sub.core_local)), up);
    [
        shields[0], shields[1], deck[0], deck[1], deck[2], deck[3], ventral[0], ventral[1],
        flanks[0], flanks[1], flanks[2], flanks[3], stern[0], stern[1], engines[0], engines[1],
        engines[2], engines[3], core,
    ]
}

fn hash_vec3(h: &mut Fnv1a64, v: Vec3) {
    h.write_f32(v.x);
    h.write_f32(v.y);
    h.write_f32(v.z);
}

fn compute_content_hash(map: &SpaceMap) -> u64 {
    let mut h = Fnv1a64::new();
    h.write_bytes(b"popgun-space/map/v1");
    h.write_f32(map.arena_radius);
    h.write_f32(map.anchor_lift);

    // Built hull data (both hulls in canonical order: Aurora, Bastion).
    for hull in &map.hulls {
        for &c in &hull.origin {
            h.write_f32(c);
        }
        h.write_f32(hull.cos);
        h.write_f32(hull.sin);
        h.write_u32(hull.boxes.len() as u32);
        for b in &hull.boxes {
            for &c in b {
                h.write_f32(c);
            }
        }
    }

    // Built obstacles in order.
    h.write_u32(map.obstacles.len() as u32);
    for o in &map.obstacles {
        for &c in &o.center {
            h.write_f32(c);
        }
        h.write_f32(o.radius);
        h.write_u8(u8::from(o.is_station));
    }

    // Built spawns (full human & bot grids).
    let aurora_spawn_count = map
        .aurora_zones
        .spawn_cols
        .saturating_mul(map.aurora_zones.spawn_rows)
        .saturating_mul(map.aurora_zones.spawn_layers)
        .saturating_mul(2);
    h.write_u32(aurora_spawn_count);
    for p in 0..aurora_spawn_count {
        hash_vec3(&mut h, map.human_spawn(p));
    }
    let bastion_spawn_count = map
        .bastion_zones
        .spawn_cols
        .saturating_mul(map.bastion_zones.spawn_rows)
        .saturating_mul(map.bastion_zones.spawn_layers);
    h.write_u32(bastion_spawn_count);
    for p in 0..bastion_spawn_count {
        hash_vec3(&mut h, map.bot_spawn(p));
    }

    // Built zones and pads.
    for bay in &map.aurora_zones.hangar_bays_x {
        h.write_f32(bay[0] as f32);
        h.write_f32(bay[1] as f32);
    }
    for &v in &map.aurora_zones.hangar_y {
        h.write_f32(v as f32);
    }
    for &v in &map.aurora_zones.hangar_z {
        h.write_f32(v as f32);
    }
    for slab in &map.aurora_zones.slabs_x {
        h.write_f32(slab[0]);
        h.write_f32(slab[1]);
    }
    for &v in &map.aurora_zones.slab_y {
        h.write_f32(v);
    }
    h.write_f32(map.aurora_zones.hangar_clear_x);
    let aurora_pad_count = map
        .aurora_zones
        .pad_cols
        .saturating_mul(map.aurora_zones.pad_rows_y.len() as u32)
        .saturating_mul(2);
    h.write_u32(aurora_pad_count);
    for pid in 0..aurora_pad_count {
        hash_vec3(&mut h, map.landed_pad(map.aurora_team, pid));
    }

    for &v in &map.bastion_zones.hangar_zone_min {
        h.write_f32(v);
    }
    for &v in &map.bastion_zones.hangar_zone_max {
        h.write_f32(v);
    }
    for &v in &map.bastion_zones.slab_x {
        h.write_f32(v);
    }
    for &v in &map.bastion_zones.slab_y {
        h.write_f32(v);
    }
    h.write_f32(map.bastion_zones.floor_z);
    h.write_f32(map.bastion_zones.ceil_z);
    h.write_f32(map.bastion_zones.bay_mouth_y);
    let bastion_pad_count = map
        .bastion_zones
        .pad_cols
        .saturating_mul(map.bastion_zones.pad_rows_y.len() as u32);
    h.write_u32(bastion_pad_count);
    for pid in 0..bastion_pad_count {
        hash_vec3(&mut h, map.landed_pad(map.bastion_team, pid));
    }

    // Built subsystem anchors + normals.
    for anchors in &map.subsystem_anchors {
        for &(pos, normal) in anchors {
            hash_vec3(&mut h, pos);
            hash_vec3(&mut h, normal);
        }
    }

    // Built launch directions and rearm points.
    for dir in &map.launch_dirs {
        for &c in dir {
            h.write_f32(c);
        }
    }
    for &c in &map.aurora_rearm_point(0) {
        h.write_f32(c);
    }
    for &c in &map.aurora_rearm_point(1) {
        h.write_f32(c);
    }
    for &c in &map.carrier_rearm_point(map.bastion_team) {
        h.write_f32(c);
    }

    h.finish()
}

impl SpaceMap {
    /// Parse a `SpaceMap` from TOML, build all derived geometry once, and validate it.
    pub fn from_toml(src: &str) -> Result<Self, String> {
        let raw: RawSpaceMap =
            toml::from_str(src).map_err(|e| format!("space map TOML parse error: {e}"))?;
        Self::from_raw(raw)
    }

    /// Built-in carriers map fixture for tests and benchmarks.
    #[cfg(any(test, feature = "test-support"))]
    #[must_use]
    pub fn test_fixture() -> Self {
        Self::from_toml(include_str!("../../../maps/carriers.toml"))
            .expect("built-in maps/carriers.toml must be valid")
    }

    fn from_raw(raw: RawSpaceMap) -> Result<Self, String> {
        check_pos_f32("arena_radius", raw.arena_radius)?;
        if raw.arena_radius > MAX_MAP_RANGE {
            return Err(format!(
                "arena_radius must be <= {MAX_MAP_RANGE} (got {})",
                raw.arena_radius
            ));
        }
        check_finite_f32("anchor_lift", raw.anchor_lift)?;
        if raw.anchor_lift < 0.0 {
            return Err(format!(
                "anchor_lift must be >= 0 (got {})",
                raw.anchor_lift
            ));
        }
        check_pos_f64("spine.half_width", raw.spine.half_width)?;
        check_pos_f64("spine.height", raw.spine.height)?;
        check_range_f64("spine.x_range", raw.spine.x_range)?;

        check_finite_f64("bridge.deck_x", raw.bridge.deck_x)?;
        check_finite_f64("bridge.deck_z_offset", raw.bridge.deck_z_offset)?;
        check_finite_f64("bridge.taper_back", raw.bridge.taper_back)?;
        check_finite_f64("bridge.taper_side", raw.bridge.taper_side)?;
        let mut tiers = Vec::with_capacity(raw.bridge.tiers.len());
        for (i, t) in raw.bridge.tiers.iter().enumerate() {
            for (j, &v) in t.iter().enumerate() {
                check_finite_f64(&format!("bridge.tiers[{i}][{j}]"), v)?;
            }
            if t[0] >= t[1] {
                return Err(format!("bridge.tiers[{i}] must satisfy x0 < x1"));
            }
            check_pos_f64(&format!("bridge.tiers[{i}][2]"), t[2])?;
            check_pos_f64(&format!("bridge.tiers[{i}][3]"), t[3])?;
            tiers.push((t[0], t[1], t[2], t[3], t[4]));
        }

        if raw.asteroids.len() > MAX_OBSTACLES {
            return Err(format!(
                "asteroids count must be <= {MAX_OBSTACLES} (got {})",
                raw.asteroids.len()
            ));
        }
        let mut asteroids = Vec::with_capacity(raw.asteroids.len());
        for (i, a) in raw.asteroids.iter().enumerate() {
            for (j, &c) in a.center.iter().enumerate() {
                check_finite_f32(&format!("asteroids[{i}].center[{j}]"), c)?;
            }
            check_pos_f32(&format!("asteroids[{i}].radius"), a.radius)?;
            asteroids.push(Obstacle {
                center: a.center,
                radius: a.radius,
                is_station: false,
            });
        }

        if raw.carriers.len() != 2 {
            return Err(format!(
                "carriers must contain exactly 2 entries (team 1 aurora, team 2 bastion), got {}",
                raw.carriers.len()
            ));
        }
        let mut aurora_opt: Option<&RawAuroraCarrier> = None;
        let mut bastion_opt: Option<&RawBastionCarrier> = None;
        for c in &raw.carriers {
            match c {
                RawCarrier::Aurora(a) => {
                    if aurora_opt.is_some() {
                        return Err("carriers must contain exactly one aurora carrier".into());
                    }
                    aurora_opt = Some(a);
                }
                RawCarrier::Bastion(b) => {
                    if bastion_opt.is_some() {
                        return Err("carriers must contain exactly one bastion carrier".into());
                    }
                    bastion_opt = Some(b);
                }
            }
        }
        let aurora = aurora_opt
            .ok_or_else(|| "carriers missing required aurora carrier (team 1)".to_string())?;
        let bastion = bastion_opt
            .ok_or_else(|| "carriers missing required bastion carrier (team 2)".to_string())?;
        if aurora.team != crate::TEAM_AURORA {
            return Err(format!(
                "carriers.aurora.team must be {} (got {})",
                crate::TEAM_AURORA,
                aurora.team
            ));
        }
        if bastion.team != crate::TEAM_BASTION {
            return Err(format!(
                "carriers.bastion.team must be {} (got {})",
                crate::TEAM_BASTION,
                bastion.team
            ));
        }

        // Validate Aurora raw parameters.
        validate_origin("carriers.aurora", aurora.origin)?;
        validate_yaw("carriers.aurora", aurora.yaw_cos, aurora.yaw_sin)?;
        validate_launch_dir("carriers.aurora", aurora.launch_local_dir)?;
        check_finite_f64("carriers.aurora.bridge_shift[0]", aurora.bridge_shift[0])?;
        check_finite_f64("carriers.aurora.bridge_shift[1]", aurora.bridge_shift[1])?;
        check_pos_f64("carriers.aurora.recess_depth", aurora.recess_depth)?;
        for (i, &r) in aurora.recesses.iter().enumerate() {
            check_range_f64(&format!("carriers.aurora.recesses[{i}]"), r)?;
        }
        if aurora.hangar_bays_x.len() != 2 {
            return Err(format!(
                "carriers.aurora.hangar_bays_x must have 2 entries (got {})",
                aurora.hangar_bays_x.len()
            ));
        }
        for (i, &b) in aurora.hangar_bays_x.iter().enumerate() {
            check_range_f64(&format!("carriers.aurora.hangar_bays_x[{i}]"), b)?;
        }
        check_range_f64("carriers.aurora.hangar_y", aurora.hangar_y)?;
        check_range_f64("carriers.aurora.hangar_z", aurora.hangar_z)?;
        if aurora.hangar_slabs_x.len() != 2 {
            return Err(format!(
                "carriers.aurora.hangar_slabs_x must have 2 entries (got {})",
                aurora.hangar_slabs_x.len()
            ));
        }
        for (i, &s) in aurora.hangar_slabs_x.iter().enumerate() {
            check_range_f32(&format!("carriers.aurora.hangar_slabs_x[{i}]"), s)?;
        }
        check_range_f32("carriers.aurora.hangar_slab_y", aurora.hangar_slab_y)?;
        check_finite_f32("carriers.aurora.rearm_local_y", aurora.rearm_local_y)?;
        check_finite_f32("carriers.aurora.rearm_local_z", aurora.rearm_local_z)?;
        check_finite_f32(
            "carriers.aurora.hangar_clear_local_y",
            aurora.hangar_clear_local_y,
        )?;
        validate_raw_profile("carriers.aurora.profile", &aurora.profile)?;
        check_pos_f64(
            "carriers.aurora.sponsons.outboard",
            aurora.sponsons.outboard,
        )?;
        check_finite_f64("carriers.aurora.sponsons.inboard", aurora.sponsons.inboard)?;
        check_pos_f64("carriers.aurora.sponsons.height", aurora.sponsons.height)?;
        check_finite_f64(
            "carriers.aurora.sponsons.taper_front",
            aurora.sponsons.taper_front,
        )?;
        check_finite_f64(
            "carriers.aurora.sponsons.taper_back",
            aurora.sponsons.taper_back,
        )?;
        check_finite_f64(
            "carriers.aurora.sponsons.taper_side",
            aurora.sponsons.taper_side,
        )?;
        for (i, m) in aurora.sponsons.mounts.iter().enumerate() {
            check_finite_f64(&format!("carriers.aurora.sponsons.mounts[{i}].x"), m.x)?;
            check_finite_f64(
                &format!("carriers.aurora.sponsons.mounts[{i}].z_top"),
                m.z_top,
            )?;
            check_pos_f64(
                &format!("carriers.aurora.sponsons.mounts[{i}].length"),
                m.length,
            )?;
        }
        validate_raw_sphere_chain("carriers.aurora.sphere_chain", &aurora.sphere_chain)?;
        validate_raw_pad_grid("carriers.aurora.pad_grid", &aurora.pad_grid)?;
        if aurora.spawn_grid.cols == 0
            || aurora.spawn_grid.rows == 0
            || aurora.spawn_grid.layers == 0
        {
            return Err("carriers.aurora.spawn_grid cols/rows/layers must be > 0".into());
        }
        check_finite_f32(
            "carriers.aurora.spawn_grid.step_x",
            aurora.spawn_grid.step_x,
        )?;
        check_finite_f32(
            "carriers.aurora.spawn_grid.base_y",
            aurora.spawn_grid.base_y,
        )?;
        check_finite_f32(
            "carriers.aurora.spawn_grid.step_y",
            aurora.spawn_grid.step_y,
        )?;
        check_finite_f32(
            "carriers.aurora.spawn_grid.base_z",
            aurora.spawn_grid.base_z,
        )?;
        check_finite_f32(
            "carriers.aurora.spawn_grid.step_z",
            aurora.spawn_grid.step_z,
        )?;
        validate_raw_subsystems("carriers.aurora.subsystems", &aurora.subsystems)?;

        // Validate Bastion raw parameters.
        validate_origin("carriers.bastion", bastion.origin)?;
        validate_yaw("carriers.bastion", bastion.yaw_cos, bastion.yaw_sin)?;
        validate_launch_dir("carriers.bastion", bastion.launch_local_dir)?;
        check_finite_f64("carriers.bastion.bridge_shift[0]", bastion.bridge_shift[0])?;
        check_finite_f64("carriers.bastion.bridge_shift[1]", bastion.bridge_shift[1])?;
        check_range_f64("carriers.bastion.bay_x", bastion.bay_x)?;
        check_pos_f64("carriers.bastion.bay_depth", bastion.bay_depth)?;
        check_finite_f64("carriers.bastion.bay_z_fracs[0]", bastion.bay_z_fracs[0])?;
        check_finite_f64("carriers.bastion.bay_z_fracs[1]", bastion.bay_z_fracs[1])?;
        for i in 0..3 {
            check_range_f32(
                &format!("carriers.bastion.hangar_zone[{i}]"),
                [bastion.hangar_zone_min[i], bastion.hangar_zone_max[i]],
            )?;
        }
        check_range_f32("carriers.bastion.hangar_slab_x", bastion.hangar_slab_x)?;
        check_range_f32("carriers.bastion.hangar_slab_y", bastion.hangar_slab_y)?;
        check_finite_f32("carriers.bastion.bay_mouth_y", bastion.bay_mouth_y)?;
        check_finite_f32(
            "carriers.bastion.rearm_launch_dist",
            bastion.rearm_launch_dist,
        )?;
        validate_raw_profile("carriers.bastion.profile", &bastion.profile)?;
        check_finite_f64(
            "carriers.bastion.rear_deck.deck_x",
            bastion.rear_deck.deck_x,
        )?;
        check_finite_f64(
            "carriers.bastion.rear_deck.deck_z_offset",
            bastion.rear_deck.deck_z_offset,
        )?;
        check_range_f64(
            "carriers.bastion.rear_deck.x_range",
            bastion.rear_deck.x_range,
        )?;
        check_pos_f64(
            "carriers.bastion.rear_deck.half_width",
            bastion.rear_deck.half_width,
        )?;
        check_finite_f64(
            "carriers.bastion.rear_deck.z_below",
            bastion.rear_deck.z_below,
        )?;
        check_finite_f64(
            "carriers.bastion.rear_deck.z_above",
            bastion.rear_deck.z_above,
        )?;
        check_finite_f64("carriers.bastion.rear_deck.taper", bastion.rear_deck.taper)?;
        check_range_f64(
            "carriers.bastion.nacelles.x_range",
            bastion.nacelles.x_range,
        )?;
        check_pos_f64(
            "carriers.bastion.nacelles.half_size",
            bastion.nacelles.half_size,
        )?;
        for (i, &[y, z]) in bastion.nacelles.centers_yz.iter().enumerate() {
            check_finite_f64(&format!("carriers.bastion.nacelles.centers_yz[{i}][0]"), y)?;
            check_finite_f64(&format!("carriers.bastion.nacelles.centers_yz[{i}][1]"), z)?;
        }
        validate_raw_sphere_chain("carriers.bastion.sphere_chain", &bastion.sphere_chain)?;
        validate_raw_pad_grid("carriers.bastion.pad_grid", &bastion.pad_grid)?;
        if bastion.spawn_grid.cols == 0
            || bastion.spawn_grid.rows == 0
            || bastion.spawn_grid.layers == 0
        {
            return Err("carriers.bastion.spawn_grid cols/rows/layers must be > 0".into());
        }
        check_finite_f32(
            "carriers.bastion.spawn_grid.base_x",
            bastion.spawn_grid.base_x,
        )?;
        check_finite_f32(
            "carriers.bastion.spawn_grid.step_x",
            bastion.spawn_grid.step_x,
        )?;
        check_finite_f32(
            "carriers.bastion.spawn_grid.base_y",
            bastion.spawn_grid.base_y,
        )?;
        check_finite_f32(
            "carriers.bastion.spawn_grid.step_y",
            bastion.spawn_grid.step_y,
        )?;
        check_finite_f32(
            "carriers.bastion.spawn_grid.base_z",
            bastion.spawn_grid.base_z,
        )?;
        check_finite_f32(
            "carriers.bastion.spawn_grid.step_z",
            bastion.spawn_grid.step_z,
        )?;
        validate_raw_subsystems("carriers.bastion.subsystems", &bastion.subsystems)?;

        // Build derived hull boxes once.
        let aurora_raw_boxes = build_aurora_boxes(aurora, &raw.spine, &raw.bridge, &tiers);
        let (bastion_raw_boxes, (bastion_floor_z, bastion_ceil_z)) =
            build_bastion_boxes(bastion, &raw.spine, &raw.bridge, &tiers);
        let hulls = [
            HullData::new(
                aurora.origin,
                aurora.yaw_cos,
                aurora.yaw_sin,
                aurora_raw_boxes,
            ),
            HullData::new(
                bastion.origin,
                bastion.yaw_cos,
                bastion.yaw_sin,
                bastion_raw_boxes,
            ),
        ];

        // Build derived obstacles (asteroids, then Aurora sphere chain + caps, then Bastion sphere chain + caps).
        let mut obstacles = asteroids.clone();
        push_sphere_chain(
            &mut obstacles,
            aurora.origin,
            aurora.yaw_cos,
            aurora.yaw_sin,
            &aurora.sphere_chain,
        );
        push_sphere_chain(
            &mut obstacles,
            bastion.origin,
            bastion.yaw_cos,
            bastion.yaw_sin,
            &bastion.sphere_chain,
        );

        let aurora_launch =
            (local_to_server(
                aurora.origin,
                aurora.yaw_cos,
                aurora.yaw_sin,
                aurora.launch_local_dir,
            ) - local_to_server(aurora.origin, aurora.yaw_cos, aurora.yaw_sin, [0.0; 3]))
            .normalize()
            .to_array();
        let bastion_launch =
            (local_to_server(
                bastion.origin,
                bastion.yaw_cos,
                bastion.yaw_sin,
                bastion.launch_local_dir,
            ) - local_to_server(bastion.origin, bastion.yaw_cos, bastion.yaw_sin, [0.0; 3]))
            .normalize()
            .to_array();

        let aurora_clear_x = local_to_server(
            aurora.origin,
            aurora.yaw_cos,
            aurora.yaw_sin,
            [0.0, aurora.hangar_clear_local_y, 0.0],
        )
        .x;

        let aurora_zones = AuroraZones {
            hangar_bays_x: [aurora.hangar_bays_x[0], aurora.hangar_bays_x[1]],
            hangar_y: aurora.hangar_y,
            hangar_z: aurora.hangar_z,
            slabs_x: [aurora.hangar_slabs_x[0], aurora.hangar_slabs_x[1]],
            slab_y: aurora.hangar_slab_y,
            pad_cols: aurora.pad_grid.cols,
            pad_x_margin: aurora.pad_grid.x_margin,
            pad_rows_y: aurora.pad_grid.rows_y.clone(),
            spawn_cols: aurora.spawn_grid.cols,
            spawn_rows: aurora.spawn_grid.rows,
            spawn_layers: aurora.spawn_grid.layers,
            spawn_step_x: aurora.spawn_grid.step_x,
            spawn_base_y: aurora.spawn_grid.base_y,
            spawn_step_y: aurora.spawn_grid.step_y,
            spawn_base_z: aurora.spawn_grid.base_z,
            spawn_step_z: aurora.spawn_grid.step_z,
            rearm_local_y: aurora.rearm_local_y,
            rearm_local_z: aurora.rearm_local_z,
            hangar_clear_x: aurora_clear_x,
        };

        let bastion_zones = BastionZones {
            hangar_zone_min: bastion.hangar_zone_min,
            hangar_zone_max: bastion.hangar_zone_max,
            slab_x: bastion.hangar_slab_x,
            slab_y: bastion.hangar_slab_y,
            floor_z: bastion_floor_z,
            ceil_z: bastion_ceil_z,
            bay_mouth_y: bastion.bay_mouth_y,
            pad_cols: bastion.pad_grid.cols,
            pad_x_margin: bastion.pad_grid.x_margin,
            pad_rows_y: bastion.pad_grid.rows_y.clone(),
            spawn_cols: bastion.spawn_grid.cols,
            spawn_rows: bastion.spawn_grid.rows,
            spawn_layers: bastion.spawn_grid.layers,
            spawn_base_x: bastion.spawn_grid.base_x,
            spawn_step_x: bastion.spawn_grid.step_x,
            spawn_base_y: bastion.spawn_grid.base_y,
            spawn_step_y: bastion.spawn_grid.step_y,
            spawn_base_z: bastion.spawn_grid.base_z,
            spawn_step_z: bastion.spawn_grid.step_z,
            rearm_launch_dist: bastion.rearm_launch_dist,
        };

        let subsystem_anchors = [
            build_subsystem_anchors(&hulls, 0, &aurora.subsystems, raw.anchor_lift),
            build_subsystem_anchors(&hulls, 1, &bastion.subsystems, raw.anchor_lift),
        ];

        let mut map = Self {
            arena_radius: raw.arena_radius,
            anchor_lift: raw.anchor_lift,
            hulls,
            aurora_team: aurora.team,
            bastion_team: bastion.team,
            asteroids,
            obstacles,
            aurora_zones,
            bastion_zones,
            launch_dirs: [aurora_launch, bastion_launch],
            subsystem_anchors,
            content_hash: 0,
        };
        map.validate()?;
        map.content_hash = compute_content_hash(&map);
        Ok(map)
    }

    /// Validate invariants of the built `SpaceMap`.
    pub fn validate(&self) -> Result<(), String> {
        check_pos_f32("arena_radius", self.arena_radius)?;
        if self.arena_radius > MAX_MAP_RANGE {
            return Err(format!(
                "arena_radius must be <= {MAX_MAP_RANGE} (got {})",
                self.arena_radius
            ));
        }
        check_finite_f32("anchor_lift", self.anchor_lift)?;
        if self.anchor_lift < 0.0 {
            return Err(format!(
                "anchor_lift must be >= 0 (got {})",
                self.anchor_lift
            ));
        }
        if self.aurora_team != crate::TEAM_AURORA || self.bastion_team != crate::TEAM_BASTION {
            return Err(format!(
                "carrier teams must be ({}, {}), got ({}, {})",
                crate::TEAM_AURORA,
                crate::TEAM_BASTION,
                self.aurora_team,
                self.bastion_team
            ));
        }
        if self.obstacles.len() > MAX_OBSTACLES {
            return Err(format!(
                "obstacles count must be <= {MAX_OBSTACLES} (got {})",
                self.obstacles.len()
            ));
        }
        for (i, o) in self.obstacles.iter().enumerate() {
            for (j, &c) in o.center.iter().enumerate() {
                check_finite_f32(&format!("obstacles[{i}].center[{j}]"), c)?;
            }
            check_pos_f32(&format!("obstacles[{i}].radius"), o.radius)?;
        }
        for (hi, hull) in self.hulls.iter().enumerate() {
            if hull.boxes.is_empty() {
                return Err(format!("hulls[{hi}].boxes must be non-empty"));
            }
            validate_origin(&format!("hulls[{hi}]"), hull.origin)?;
            validate_yaw(&format!("hulls[{hi}]"), hull.cos, hull.sin)?;
            for (bi, b) in hull.boxes.iter().enumerate() {
                for (ci, &v) in b.iter().enumerate() {
                    check_finite_f32(&format!("hulls[{hi}].boxes[{bi}][{ci}]"), v)?;
                }
            }
        }
        for (hi, dir) in self.launch_dirs.iter().enumerate() {
            for (ci, &v) in dir.iter().enumerate() {
                check_finite_f32(&format!("launch_dirs[{hi}][{ci}]"), v)?;
            }
            if Vec3::from(*dir).length_squared() <= 1e-6 {
                return Err(format!("launch_dirs[{hi}] must be non-zero"));
            }
        }
        for (hi, anchors) in self.subsystem_anchors.iter().enumerate() {
            for (ai, &(pos, normal)) in anchors.iter().enumerate() {
                if !pos.is_finite() || !normal.is_finite() {
                    return Err(format!(
                        "subsystem_anchors[{hi}][{ai}] must have finite position and normal"
                    ));
                }
            }
        }
        Ok(())
    }

    /// Deterministic 64-bit FNV-1a hash of the built map geometry, zones, spawns, and anchors.
    #[must_use]
    pub const fn content_hash(&self) -> u64 {
        self.content_hash
    }

    pub(crate) fn hull_data(&self, hull: Hull) -> &HullData {
        match hull {
            Hull::Aurora => &self.hulls[0],
            Hull::Bastion => &self.hulls[1],
        }
    }

    pub(crate) fn aurora_to_server(&self, local: [f32; 3]) -> Vec3 {
        let h = &self.hulls[0];
        local_to_server(h.origin, h.cos, h.sin, local)
    }

    pub(crate) fn bastion_to_server(&self, local: [f32; 3]) -> Vec3 {
        let h = &self.hulls[1];
        local_to_server(h.origin, h.cos, h.sin, local)
    }

    // -----------------------------------------------------------------------------------------
    // Geometry & query API mirroring `carriers.rs` free functions.
    // -----------------------------------------------------------------------------------------

    #[must_use]
    pub fn arena_radius(&self) -> f32 {
        self.arena_radius
    }

    #[must_use]
    pub fn obstacles(&self) -> &[Obstacle] {
        &self.obstacles
    }

    #[must_use]
    pub fn hull_boxes(&self, hull: Hull) -> &[LocalBox] {
        &self.hull_data(hull).boxes
    }

    #[must_use]
    pub fn sweep_hull(
        &self,
        hull_kind: Hull,
        from: Vec3,
        to: Vec3,
        radius: f32,
    ) -> Option<HullContact> {
        sweep_hull_data(self.hull_data(hull_kind), hull_kind, from, to, radius)
    }

    #[must_use]
    pub fn sweep_hulls(&self, from: Vec3, to: Vec3, radius: f32) -> Option<HullContact> {
        [Hull::Aurora, Hull::Bastion]
            .into_iter()
            .filter_map(|kind| self.sweep_hull(kind, from, to, radius))
            .min_by(|a, b| {
                (a.t, a.depth)
                    .partial_cmp(&(b.t, b.depth))
                    .unwrap_or(std::cmp::Ordering::Equal)
            })
    }

    #[must_use]
    pub fn raycast_hulls(&self, from: [f32; 3], to: [f32; 3]) -> Option<HullContact> {
        self.sweep_hulls(Vec3::from(from), Vec3::from(to), 0.0)
    }

    #[must_use]
    pub fn probe_hull_clearance(
        &self,
        from: [f32; 3],
        to: [f32; 3],
        radius: f32,
    ) -> Option<(f32, [f32; 3])> {
        self.sweep_hulls(Vec3::from(from), Vec3::from(to), radius)
            .map(|c| (c.t, c.normal.to_array()))
    }

    #[must_use]
    pub fn hull_of_team(&self, team: u8) -> Hull {
        if team == self.aurora_team {
            Hull::Aurora
        } else {
            Hull::Bastion
        }
    }

    #[must_use]
    pub fn team_of_hull(&self, hull: Hull) -> u8 {
        match hull {
            Hull::Aurora => self.aurora_team,
            Hull::Bastion => self.bastion_team,
        }
    }

    #[must_use]
    pub fn carrier_origin(&self, hull: Hull) -> Vec3 {
        self.hull_data(hull).to_server(Vec3::ZERO)
    }

    #[must_use]
    pub fn carrier_yaw_rad(&self, hull: Hull) -> f32 {
        let h = self.hull_data(hull);
        h.sin.atan2(h.cos)
    }

    #[must_use]
    pub fn resolve_carrier_contact(
        &self,
        from: Vec3,
        to: Vec3,
        radius: f32,
    ) -> Option<crate::CarrierContact> {
        let hit = self.sweep_hulls(from, to, radius)?;
        let contact = from + (to - from) * hit.t;
        Some(crate::CarrierContact {
            normal: hit.normal,
            position: self.separate_from_hulls(contact + hit.normal * (hit.depth + 0.25), radius),
        })
    }

    #[must_use]
    pub fn aurora_hangar_clear_x(&self) -> f32 {
        self.aurora_zones.hangar_clear_x
    }

    #[must_use]
    pub fn human_spawn(&self, player: u32) -> Vec3 {
        let z = &self.aurora_zones;
        let bay = (player & 1) as usize;
        let local = player >> 1;
        let col = local % z.spawn_cols;
        let row = (local / z.spawn_cols) % z.spawn_rows;
        let layer = (local / (z.spawn_cols * z.spawn_rows)) % z.spawn_layers;
        let signed_col = if col.is_multiple_of(2) {
            (col / 2) as i32
        } else {
            -((col / 2 + 1) as i32)
        };
        let [xa, xb] = z.hangar_bays_x[bay];
        let x_center = ((xa + xb) * 0.5) as f32;
        self.aurora_to_server([
            x_center + z.spawn_step_x * signed_col as f32,
            z.spawn_base_y + z.spawn_step_y * row as f32,
            z.spawn_base_z + z.spawn_step_z * layer as f32,
        ])
    }

    #[must_use]
    pub fn bot_spawn(&self, player: u32) -> Vec3 {
        let z = &self.bastion_zones;
        let i = player;
        let m = i % z.spawn_cols;
        let k = if m == 0 {
            0
        } else if m % 2 == 1 {
            (m as i32 + 1) / 2
        } else {
            -(m as i32 / 2)
        };
        let row = ((i / z.spawn_cols) % z.spawn_rows) as f32;
        let layer = ((i / (z.spawn_cols * z.spawn_rows)) % z.spawn_layers) as f32;
        self.bastion_to_server([
            z.spawn_base_x + z.spawn_step_x * k as f32,
            z.spawn_base_y + z.spawn_step_y * row,
            z.spawn_base_z + z.spawn_step_z * layer,
        ])
    }

    #[must_use]
    pub fn carrier_spawn(&self, team: u8, slot: usize) -> [f32; 3] {
        let slot = slot as u32;
        match self.hull_of_team(team) {
            Hull::Aurora => self.human_spawn(slot),
            Hull::Bastion => self.bot_spawn(slot),
        }
        .to_array()
    }

    #[must_use]
    pub fn is_in_team_hangar_zone(&self, team: u8, pos: Vec3) -> bool {
        match self.hull_of_team(team) {
            Hull::Aurora => {
                let z = &self.aurora_zones;
                let l = self.hulls[0].to_local(pos);
                let in_yz = (z.hangar_y[0] as f32..=z.hangar_y[1] as f32 + 1.0).contains(&l.y)
                    && (z.hangar_z[0] as f32 - 1.0..=z.hangar_z[1] as f32 + 1.0).contains(&l.z);
                in_yz
                    && z.hangar_bays_x
                        .iter()
                        .any(|&[xa, xb]| (xa as f32 - 1.0..=xb as f32 + 1.0).contains(&l.x))
            }
            Hull::Bastion => {
                let z = &self.bastion_zones;
                let l = self.hulls[1].to_local(pos).to_array();
                (0..3).all(|i| (z.hangar_zone_min[i]..=z.hangar_zone_max[i]).contains(&l[i]))
            }
        }
    }

    #[must_use]
    pub fn is_in_hangar_zone(&self, pos: [f32; 3]) -> bool {
        let pos = Vec3::from(pos);
        self.is_in_team_hangar_zone(self.aurora_team, pos)
            || self.is_in_team_hangar_zone(self.bastion_team, pos)
    }

    #[must_use]
    pub fn is_in_team_resupply_zone(&self, team: u8, pos: Vec3, range: f32) -> bool {
        match self.hull_of_team(team) {
            Hull::Aurora => {
                let local_x = self.hulls[0].to_local(pos).x;
                let b0_min = self.aurora_zones.hangar_bays_x[0][0];
                let b1_max = self.aurora_zones.hangar_bays_x[1][1];
                if local_x >= b0_min as f32 {
                    self.is_in_team_hangar_zone(team, pos)
                        || pos.distance(self.human_spawn(0)) <= range
                } else if local_x <= b1_max as f32 {
                    self.is_in_team_hangar_zone(team, pos)
                        || pos.distance(self.human_spawn(1)) <= range
                } else {
                    false
                }
            }
            Hull::Bastion => {
                pos.distance(self.bot_spawn(0)) <= range || self.is_in_team_hangar_zone(team, pos)
            }
        }
    }

    #[must_use]
    pub fn is_in_interior_footprint(&self, team: u8, pos: Vec3) -> bool {
        match self.hull_of_team(team) {
            Hull::Aurora => {
                let z = &self.aurora_zones;
                let l = self.hulls[0].to_local(pos);
                let in_yz = (z.slab_y[0]..=z.slab_y[1]).contains(&l.y)
                    && (z.hangar_z[0] as f32..=z.hangar_z[1] as f32).contains(&l.z);
                in_yz && z.slabs_x.iter().any(|&[xa, xb]| (xa..=xb).contains(&l.x))
            }
            Hull::Bastion => {
                let z = &self.bastion_zones;
                let l = self.hulls[1].to_local(pos);
                (z.slab_x[0]..=z.slab_x[1]).contains(&l.x)
                    && (z.slab_y[0]..=z.slab_y[1]).contains(&l.y)
                    && (z.floor_z..=z.ceil_z).contains(&l.z)
            }
        }
    }

    fn aurora_pad_in_bay(&self, bay_idx: usize, slot: u32) -> Vec3 {
        let z = &self.aurora_zones;
        let [xa, xb] = z.slabs_x[bay_idx & 1];
        let col = slot % z.pad_cols;
        let row = (slot / z.pad_cols) as usize % z.pad_rows_y.len();
        let step_x = (xb - xa - 2.0 * z.pad_x_margin) / (z.pad_cols - 1) as f32;
        let x = xa + z.pad_x_margin + col as f32 * step_x;
        let y = z.pad_rows_y[row];
        let pad_z = z.hangar_z[0] as f32 + PAD_HEIGHT_ABOVE_FLOOR;
        self.aurora_to_server([x, y, pad_z])
    }

    #[must_use]
    pub fn landed_pad(&self, team: u8, pid: u32) -> Vec3 {
        match self.hull_of_team(team) {
            Hull::Aurora => {
                let bay = (pid as usize) & 1;
                self.aurora_pad_in_bay(bay, pid >> 1)
            }
            Hull::Bastion => {
                let z = &self.bastion_zones;
                let col = pid % z.pad_cols;
                let row = (pid / z.pad_cols) as usize % z.pad_rows_y.len();
                let step_x =
                    (z.slab_x[1] - z.slab_x[0] - 2.0 * z.pad_x_margin) / (z.pad_cols - 1) as f32;
                let x = z.slab_x[0] + z.pad_x_margin + col as f32 * step_x;
                let y = z.pad_rows_y[row];
                self.bastion_to_server([x, y, z.floor_z + PAD_HEIGHT_ABOVE_FLOOR])
            }
        }
    }

    fn asteroids_block_sweep(&self, from: Vec3, to: Vec3, ship_radius: f32) -> bool {
        self.asteroids.iter().any(|o| {
            sphere_sweep_hit(from, to, Vec3::from(o.center), o.radius + ship_radius).is_some()
        })
    }

    fn team_bay_mouths(&self, team: u8) -> ([Option<(usize, Vec3)>; 2], Vec3) {
        let launch = Vec3::from(self.launch_direction(team));
        match self.hull_of_team(team) {
            Hull::Aurora => {
                let az = &self.aurora_zones;
                let z = ((az.hangar_z[0] + az.hangar_z[1]) * 0.5) as f32;
                let y = az.hangar_y[0] as f32;
                let m0 = self.aurora_to_server([
                    ((az.hangar_bays_x[0][0] + az.hangar_bays_x[0][1]) * 0.5) as f32,
                    y,
                    z,
                ]);
                let m1 = self.aurora_to_server([
                    ((az.hangar_bays_x[1][0] + az.hangar_bays_x[1][1]) * 0.5) as f32,
                    y,
                    z,
                ]);
                ([Some((0, m0)), Some((1, m1))], launch)
            }
            Hull::Bastion => {
                let bz = &self.bastion_zones;
                let xm = (bz.slab_x[0] + bz.slab_x[1]) * 0.5;
                let m0 =
                    self.bastion_to_server([xm, bz.bay_mouth_y, (bz.floor_z + bz.ceil_z) * 0.5]);
                ([Some((0, m0)), None], launch)
            }
        }
    }

    #[must_use]
    pub fn exterior_dock_plan(&self, team: u8, pid: u32, pos: Vec3) -> Option<ExteriorDockPlan> {
        let (mouths, launch) = self.team_bay_mouths(team);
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
        if self.sweep_hulls(pos, mouth, DEFAULT_SHIP_RADIUS).is_some() {
            return None;
        }
        if self.asteroids_block_sweep(pos, mouth, DEFAULT_SHIP_RADIUS) {
            return None;
        }
        let hull = self.hull_of_team(team);
        let pad = match hull {
            Hull::Aurora => self.aurora_pad_in_bay(bay_idx, pid >> 1),
            Hull::Bastion => self.landed_pad(team, pid),
        };
        let data = self.hull_data(hull);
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

    #[must_use]
    pub fn can_request_dock(&self, team: u8, pos: Vec3) -> bool {
        self.is_in_interior_footprint(team, pos) || self.exterior_dock_plan(team, 0, pos).is_some()
    }

    /// Pad target for an in-bay landing approach: stays in the same Aurora bay the ship is
    /// currently inside so the autopilot never crosses the divider between Bay 01 and Bay 02.
    pub(crate) fn approach_pad(&self, team: u8, pid: u32, pos: Vec3) -> Vec3 {
        match self.hull_of_team(team) {
            Hull::Aurora => {
                let l = self.hull_data(Hull::Aurora).to_local(pos);
                let bay = usize::from(l.x <= self.aurora_zones.hangar_bays_x[1][1] as f32);
                self.aurora_pad_in_bay(bay, pid >> 1)
            }
            Hull::Bastion => self.landed_pad(team, pid),
        }
    }

    #[cfg(test)]
    pub(crate) fn with_extra_obstacle(&self, obstacle: Obstacle) -> Self {
        let mut cloned = self.clone();
        if !obstacle.is_station {
            cloned.asteroids.push(obstacle.clone());
        }
        cloned.obstacles.push(obstacle);
        cloned
    }

    #[must_use]
    pub fn separate_from_hulls(&self, pos: Vec3, radius: f32) -> Vec3 {
        separate_hull_pair(&self.hulls, pos, radius)
    }

    #[must_use]
    pub fn hull_penetration(&self, pos: [f32; 3], radius: f32) -> f32 {
        let pos = Vec3::from(pos);
        self.separate_from_hulls(pos, radius).distance(pos)
    }

    #[must_use]
    pub fn subsystem_anchors(&self, hull: Hull) -> &[(Vec3, Vec3); SUBSYSTEM_ANCHOR_COUNT] {
        match hull {
            Hull::Aurora => &self.subsystem_anchors[0],
            Hull::Bastion => &self.subsystem_anchors[1],
        }
    }

    #[must_use]
    pub fn outer_mount_normal(&self, pos: Vec3) -> Option<Vec3> {
        const MAX_DIST_SQ: f32 = 10.0 * 10.0;
        let mut best: Option<(f32, Vec3)> = None;
        for hull in [Hull::Aurora, Hull::Bastion] {
            for &(anchor_pos, normal) in &self.subsystem_anchors(hull)[..OUTER_ANCHOR_COUNT] {
                let d2 = pos.distance_squared(anchor_pos);
                if d2 <= MAX_DIST_SQ && best.is_none_or(|(b, _)| d2 < b) {
                    best = Some((d2, normal));
                }
            }
        }
        best.map(|(_, n)| n)
    }

    #[must_use]
    pub fn aurora_launch_direction(&self) -> [f32; 3] {
        self.launch_dirs[0]
    }

    #[must_use]
    pub fn bot_launch_direction(&self) -> [f32; 3] {
        self.launch_dirs[1]
    }

    #[must_use]
    pub fn launch_direction(&self, team: u8) -> [f32; 3] {
        match self.hull_of_team(team) {
            Hull::Aurora => self.launch_dirs[0],
            Hull::Bastion => self.launch_dirs[1],
        }
    }

    #[must_use]
    pub fn aurora_rearm_point(&self, slot: u32) -> [f32; 3] {
        let z = &self.aurora_zones;
        let [xa, xb] = z.hangar_bays_x[(slot & 1) as usize];
        let x_center = ((xa + xb) * 0.5) as f32;
        self.aurora_to_server([x_center, z.rearm_local_y, z.rearm_local_z])
            .to_array()
    }

    #[must_use]
    pub fn carrier_rearm_point(&self, team: u8) -> [f32; 3] {
        match self.hull_of_team(team) {
            Hull::Aurora => self.aurora_rearm_point(0),
            Hull::Bastion => {
                let s = self.bot_spawn(0);
                let d = Vec3::from(self.launch_direction(team));
                (s + d * self.bastion_zones.rearm_launch_dist).to_array()
            }
        }
    }
}

#[cfg(test)]
pub(crate) fn aurora_to_server(local: [f32; 3]) -> Vec3 {
    SpaceMap::test_fixture().aurora_to_server(local)
}

#[cfg(test)]
pub(crate) fn bastion_to_server(local: [f32; 3]) -> Vec3 {
    SpaceMap::test_fixture().bastion_to_server(local)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::SpaceConfig;

    const CARRIERS_TOML: &str = include_str!("../../../maps/carriers.toml");

    #[test]
    fn golden_content_hash_is_stable_and_crlf_invariant() {
        let lf = SpaceMap::from_toml(CARRIERS_TOML).expect("parse LF carriers.toml");
        let crlf_src = CARRIERS_TOML.replace('\n', "\r\n");
        let crlf = SpaceMap::from_toml(&crlf_src).expect("parse CRLF carriers.toml");
        assert_eq!(lf.content_hash(), crlf.content_hash());
        assert_eq!(lf, crlf);

        // Golden hash sentinel (updated only when maps/carriers.toml geometry changes intentionally).
        const GOLDEN_HASH: u64 = 0x8264_47b8_e9c5_ec43;
        assert_eq!(
            lf.content_hash(),
            GOLDEN_HASH,
            "golden hash mismatch: actual = 0x{:016x}",
            lf.content_hash()
        );

        // SpaceConfig::map PartialEq (different Arcs with same hash are equal) & validate delegation.
        let cfg_a = SpaceConfig {
            map: Some(std::sync::Arc::new(lf)),
            ..SpaceConfig::test_fixture()
        };
        let cfg_b = SpaceConfig {
            map: Some(std::sync::Arc::new(crlf)),
            ..SpaceConfig::test_fixture()
        };
        assert_eq!(cfg_a, cfg_b);
        cfg_a.validate().expect("SpaceConfig with valid map");
    }

    #[test]
    fn parser_rejects_unknown_missing_and_bad_keys() {
        // Unknown top-level key.
        let unknown = format!("unexpected_knob = 42\n{CARRIERS_TOML}");
        let err = SpaceMap::from_toml(&unknown).unwrap_err();
        assert!(
            err.contains("unexpected_knob"),
            "expected unknown key name in error, got: {err}"
        );

        // Missing required key.
        let missing = CARRIERS_TOML.replace("arena_radius = 8000.0", "");
        let err = SpaceMap::from_toml(&missing).unwrap_err();
        assert!(
            err.contains("arena_radius"),
            "expected missing key name in error, got: {err}"
        );

        // Bad value (negative arena_radius).
        let bad_val = CARRIERS_TOML.replace("arena_radius = 8000.0", "arena_radius = -10.0");
        let err = SpaceMap::from_toml(&bad_val).unwrap_err();
        assert!(
            err.contains("arena_radius"),
            "expected bad key name in error, got: {err}"
        );
    }

    #[test]
    fn validate_rejects_wrong_carrier_count() {
        let split_at = CARRIERS_TOML
            .rfind("[[carriers]]")
            .expect("second carrier section");
        let one_carrier = &CARRIERS_TOML[..split_at];
        let err = SpaceMap::from_toml(one_carrier).unwrap_err();
        assert!(
            err.contains("carriers"),
            "expected carriers count error, got: {err}"
        );
    }
}
