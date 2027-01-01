//! Shared carrier hull geometry primitives, box builders, swept-sphere collision math,
//! and subsystem anchor index constants used by [`crate::SpaceMap`] and Space rules.
//!
//! Layout parameters live in the map TOML file (e.g. `maps/carriers.toml`), converted from
//! Unreal world metres to server axes `(ueY, ueZ, -ueX)`. Local carrier frame: `+X` bow.

use glam::Vec3;

use crate::Obstacle;

pub(crate) fn ue_to_server(ue: [f32; 3]) -> Vec3 {
    Vec3::new(ue[1], ue[2], -ue[0])
}

pub(crate) fn hull_sphere(center: Vec3, radius: f32) -> Obstacle {
    Obstacle {
        center: center.to_array(),
        radius,
        is_station: true,
    }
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
/// Vertical offset above hangar floor top (`DEFAULT_SHIP_RADIUS + 0.25 m`).
pub const PAD_HEIGHT_ABOVE_FLOOR: f32 = 4.25;
/// Maximum distance from a team's bay mouth within which an exterior dock request is accepted.
pub const EXTERIOR_DOCK_RANGE: f32 = 600.0;

/// Total static subsystem anchors per carrier (`OUTER_ANCHOR_COUNT` outer + 1 internal core).
pub const SUBSYSTEM_ANCHOR_COUNT: usize = 19;
/// Outer static subsystem anchors per carrier (everything except the internal core).
pub const OUTER_ANCHOR_COUNT: usize = 18;
/// Index ranges inside [`crate::SpaceMap::subsystem_anchors`].
pub const ANCHOR_SHIELDS: std::ops::Range<usize> = 0..2;
pub const ANCHOR_DECK_TURRETS: std::ops::Range<usize> = 2..6;
pub const ANCHOR_VENTRAL_TURRETS: std::ops::Range<usize> = 6..8;
pub const ANCHOR_FLANK_TURRETS: std::ops::Range<usize> = 8..12;
pub const ANCHOR_STERN_TURRETS: std::ops::Range<usize> = 12..14;
pub const ANCHOR_TURRETS: std::ops::Range<usize> = 2..14;
pub const ANCHOR_ENGINES: std::ops::Range<usize> = 14..18;
pub const ANCHOR_CORE: usize = 18;

/// Planned waypoints for an exterior docking approach into the nearest own carrier bay.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ExteriorDockPlan {
    pub bay_idx: usize,
    pub mouth: Vec3,
    pub above_pad: Vec3,
    pub pad: Vec3,
}

pub(crate) struct Profile {
    /// `[x, half_width, top_height, bottom_height, centre_z]`, ascending `x`.
    pub(crate) stations: Vec<[f64; 5]>,
    /// Shoulder height as a fraction of `top_height`.
    pub(crate) shoulder: f64,
    pub(crate) chamfer_drop: f64,
    pub(crate) chamfer_half_width: f64,
    pub(crate) deck_half_width: f64,
}

impl Profile {
    pub(crate) fn at(&self, x: f64) -> [f64; 4] {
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

    pub(crate) fn deck_z(&self, x: f64) -> f64 {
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

pub(crate) fn quantise(v: f64) -> f64 {
    (v * 16.0).round() / 16.0
}

pub(crate) fn quantise_box(b: [f64; 6]) -> [f64; 6] {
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
pub(crate) fn tapered(b: [f64; 6], front: f64, back: f64, lo: f64, hi: f64) -> [[f64; 6]; 2] {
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
pub(crate) fn flip_y(b: [f64; 6]) -> [f64; 6] {
    [b[0], -b[4], b[2], b[3], -b[1], b[5]]
}

pub(crate) fn bridge_boxes_with_params(
    profile: &Profile,
    shift: [f64; 2],
    deck_x: f64,
    deck_z_offset: f64,
    taper_back: f64,
    taper_side: f64,
    tiers: &[(f64, f64, f64, f64, f64)],
) -> Vec<[f64; 6]> {
    let mut z = profile.deck_z(deck_x) + deck_z_offset;
    let mut out = Vec::new();
    for &(x0, x1, hw, h, fs) in tiers {
        let b = [
            x0 + shift[0],
            shift[1] - hw,
            z,
            x1 + shift[0],
            shift[1] + hw,
            z + h,
        ];
        out.extend(tapered(b, fs, taper_back, taper_side, taper_side).map(flip_y));
        z += h;
    }
    out
}

/// Hull slabs per segment with the spine, minus `cuts`.
pub(crate) fn hull_body_with_spine(
    p: &Profile,
    forced: &[f64],
    cuts: &[[f64; 6]],
    spine_x: (f64, f64),
    spine_half_width: f64,
    spine_height: f64,
) -> Vec<[f64; 6]> {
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
        if pair[0] >= spine_x.0 - 1e-9 && pair[1] <= spine_x.1 + 1e-9 {
            let (ta, tb) = (p.at(pair[0]), p.at(pair[1]));
            let low = (ta[3] + ta[1]).min(tb[3] + tb[1]) - p.chamfer_drop;
            let top = (ta[3] + ta[1]).max(tb[3] + tb[1]) + spine_height;
            segment.push([
                xa,
                -spine_half_width,
                quantise(low),
                xb,
                spine_half_width,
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

#[derive(Clone, Debug)]
pub(crate) struct HullData {
    pub(crate) origin: [f32; 3],
    pub(crate) cos: f32,
    pub(crate) sin: f32,
    pub(crate) boxes: Vec<LocalBox>,
    pub(crate) bound: LocalBox,
}

impl HullData {
    pub(crate) fn new(origin: [f32; 3], cos: f32, sin: f32, raw: Vec<[f64; 6]>) -> Self {
        let boxes: Vec<LocalBox> = raw
            .into_iter()
            .map(|b| quantise_box(b).map(|v| v as f32))
            .collect();
        let mut bound = boxes.first().copied().unwrap_or([0.0; 6]);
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
    pub(crate) fn to_local(&self, p: Vec3) -> Vec3 {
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

    pub(crate) fn to_server(&self, l: Vec3) -> Vec3 {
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
    pub(crate) fn dir_to_server(&self, l: Vec3) -> Vec3 {
        let ue = self.dir_to_ue(l);
        Vec3::new(ue.y, ue.z, -ue.x)
    }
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

pub(crate) fn sweep_hull_data(
    hull: &HullData,
    hull_kind: Hull,
    from: Vec3,
    to: Vec3,
    radius: f32,
) -> Option<HullContact> {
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

pub(crate) fn separate_hull_pair(hulls: &[HullData; 2], pos: Vec3, radius: f32) -> Vec3 {
    let mut pos = pos;
    for hull in hulls {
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

#[cfg(test)]
mod tests {
    use super::*;
    use crate::SpaceMap;

    const SHIP_RADIUS: f32 = 4.0;
    const R: f32 = 4.0;
    const AURORA_HANGAR_BAYS_X: [(f64, f64); 2] = [(-590.0, -340.0), (-920.0, -670.0)];
    const AURORA_HANGAR_Z: (f64, f64) = (-50.0, 12.0);
    const BASTION_BAY_X: (f64, f64) = (-120.0, 400.0);

    fn map() -> SpaceMap {
        SpaceMap::test_fixture()
    }

    fn clearance(p: Vec3, obstacles: &[Obstacle]) -> f32 {
        obstacles
            .iter()
            .map(|o| p.distance(Vec3::from(o.center)) - o.radius - SHIP_RADIUS)
            .fold(f32::INFINITY, f32::min)
    }

    fn at(m: &SpaceMap, hull: Hull, x: f32, y: f32, z: f32) -> Vec3 {
        m.hull_data(hull).to_server(Vec3::new(x, y, z))
    }

    fn local_normal(m: &SpaceMap, hull: Hull, c: &HullContact) -> Vec3 {
        let d = m.hull_data(hull);
        let ue = Vec3::new(-c.normal.z, c.normal.x, c.normal.y);
        Vec3::new(
            ue.x * d.cos + ue.y * d.sin,
            -ue.x * d.sin + ue.y * d.cos,
            ue.z,
        )
    }

    #[test]
    fn hull_spheres_match_contract_transform() {
        let m = map();
        let obstacles = m.obstacles();
        let near = |c: Vec3, r: f32| {
            obstacles
                .iter()
                .any(|o| Vec3::from(o.center).distance(c) < 0.01 && o.radius == r)
        };
        assert!(near(m.aurora_to_server([0.0, 0.0, -48.0]), 107.0));
        assert!(near(m.aurora_to_server([1200.0, 150.0, -48.0]), 107.0));
        assert!(near(m.aurora_to_server([1300.0, 0.0, -48.0]), 100.0));
        assert!(near(m.aurora_to_server([-1250.0, 0.0, -48.0]), 100.0));
        assert!(near(m.bastion_to_server([0.0, 0.0, 0.0]), 125.0));
        assert!(near(m.bastion_to_server([1200.0, 0.0, 0.0]), 125.0));
        assert!(near(m.bastion_to_server([1275.0, 0.0, 0.0]), 125.0));
        assert!(near(m.bastion_to_server([-1255.0, 0.0, 0.0]), 125.0));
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
        let m = map();
        let obstacles = m.obstacles();
        let arena = m.arena_radius();
        let mut seen = Vec::new();
        for n in 0..256 {
            let p = m.human_spawn(n);
            let l = m.hull_data(Hull::Aurora).to_local(p);
            let (xa, xb) = AURORA_HANGAR_BAYS_X[(n & 1) as usize];
            assert!(
                (xa as f32 + 10.0..=xb as f32 - 10.0).contains(&l.x)
                    && (-270.0..=-180.0).contains(&l.y),
                "{n} {l}"
            );
            assert!((-40.0..=2.0).contains(&l.z), "{n} {l}");
            assert!(
                m.separate_from_hulls(p, 10.0) == p,
                "human {n} inside a hull box"
            );
            assert!(p.length() < arena);
            seen.push(p);
        }
        for id in 0..156 {
            let p = m.bot_spawn(id);
            assert!(clearance(p, obstacles) > 30.0, "bot {id} {p}");
            assert!(p.length() < arena);
            seen.push(p);
        }
        for (i, a) in seen.iter().enumerate() {
            assert!(
                seen[i + 1..].iter().all(|b| a.distance(*b) > 9.99),
                "duplicate spawn {a}"
            );
        }
        assert!(
            m.bot_spawn(0)
                .distance(m.bastion_to_server([140.0, -175.0, -15.0]))
                < 0.05
        );
        assert!(
            m.human_spawn(0)
                .distance(m.aurora_to_server([-465.0, -244.0, -27.0]))
                < 0.01
        );
        assert!(
            m.human_spawn(1)
                .distance(m.aurora_to_server([-795.0, -244.0, -27.0]))
                < 0.01
        );
    }

    #[test]
    fn hull_spheres_stay_in_bounds_and_off_asteroids() {
        let m = map();
        let (asteroids, hulls): (Vec<_>, Vec<_>) =
            m.obstacles().iter().partition(|o| !o.is_station);
        let arena = m.arena_radius();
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
        let m = map();
        let aurora_y = m.hull_data(Hull::Aurora).origin[2] - 48.0;
        let aurora: Vec<_> = m
            .obstacles()
            .iter()
            .filter(|o| o.is_station && o.center[1] == aurora_y)
            .collect();
        assert_eq!(aurora.len(), 53);
        let mut ux = -1200.0_f32;
        while ux <= 1200.0 {
            let mut uy = -150.0_f32;
            while uy <= 150.0 {
                let p = m.aurora_to_server([ux, uy, 0.0]);
                let blocked = aurora
                    .iter()
                    .any(|o| (p.x - o.center[0]).hypot(p.z - o.center[2]) < o.radius);
                assert!(blocked, "vertical gap at local ({ux},{uy})");
                uy += 5.0;
            }
            ux += 5.0;
        }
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
                m.aurora_to_server([1400.0, 0.0, 0.0]).z,
                m.aurora_to_server([-1350.0, 0.0, 0.0]).z,
            )
        );
        let top = aurora
            .iter()
            .map(|o| o.center[1] + o.radius)
            .fold(f32::NEG_INFINITY, f32::max);
        assert!(
            (top - (m.hull_data(Hull::Aurora).origin[2] + 58.0)).abs() < 1.5,
            "{top}"
        );
    }

    #[test]
    fn bot_launch_direction_leaves_the_hangar_clear_of_hulls() {
        let m = map();
        let obstacles = m.obstacles();
        let dir = Vec3::from(m.bot_launch_direction());
        assert!((dir.length() - 1.0).abs() < 1e-4);
        for id in 0..39 {
            let start = m.bot_spawn(id);
            for step in 0..=60 {
                let p = start + dir * (step as f32 * 5.0);
                assert!(clearance(p, obstacles) > 0.0, "bot {id} step {step}");
            }
        }
    }

    #[test]
    fn hull_boxes_are_valid_bounded_and_not_giant() {
        let m = map();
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
            let boxes = m.hull_boxes(hull);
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
        let m = map();
        let from = at(&m, Hull::Aurora, 500.0, 600.0, -20.0);
        let to = at(&m, Hull::Aurora, 500.0, -50.0, -20.0);
        let c = m.sweep_hulls(from, to, R).expect("flank hit");
        let n = local_normal(&m, Hull::Aurora, &c);
        assert!(n.distance(Vec3::Y) < 1e-4, "{n}");
        assert!(c.t > 0.5 && c.t < 0.7, "{}", c.t);
    }

    #[test]
    fn bridge_deck_gap_passes_but_bridge_face_hits() {
        let m = map();
        let (y, z) = (-150.0, 67.0);
        let gap = m.sweep_hulls(
            at(&m, Hull::Aurora, -1300.0, y, z),
            at(&m, Hull::Aurora, -300.0, y, z),
            R,
        );
        assert!(gap.is_none(), "{gap:?}");
        let (from, to) = (
            at(&m, Hull::Aurora, -1300.0, y, 85.0),
            at(&m, Hull::Aurora, -300.0, y, 85.0),
        );
        let hit = m.sweep_hulls(from, to, R).expect("bridge hit");
        assert!(local_normal(&m, Hull::Aurora, &hit).distance(-Vec3::X) < 1e-4);
    }

    #[test]
    fn hangar_floor_roof_walls_and_divider_block_but_both_exits_are_open() {
        let m = map();
        let a = Hull::Aurora;
        for bay_x in [-465.0, -795.0] {
            let inside = at(&m, a, bay_x, -220.0, -19.0);
            let cases = [
                (inside, at(&m, a, bay_x, -220.0, 200.0), -Vec3::Z),
                (inside, at(&m, a, bay_x, -220.0, -200.0), Vec3::Z),
                (
                    at(&m, a, bay_x, -100.0, 300.0),
                    at(&m, a, bay_x, -100.0, 0.0),
                    Vec3::Z,
                ),
                (at(&m, a, bay_x, -220.0, -300.0), inside, -Vec3::Z),
                (inside, at(&m, a, bay_x, -100.0, -19.0), -Vec3::Y),
                (inside, at(&m, a, bay_x + 200.0, -220.0, -19.0), -Vec3::X),
                (inside, at(&m, a, bay_x - 200.0, -220.0, -19.0), Vec3::X),
            ];
            for (from, to, want) in cases {
                let hit = m.sweep_hulls(from, to, R).expect("wall hit");
                assert!(
                    local_normal(&m, a, &hit).distance(want) < 1e-4,
                    "{bay_x} {want}"
                );
            }
            assert!(
                m.sweep_hulls(inside, at(&m, a, bay_x, -600.0, -19.0), R)
                    .is_none(),
                "bay {bay_x} exit blocked"
            );
        }
        let across = m
            .sweep_hulls(
                at(&m, a, -465.0, -220.0, -19.0),
                at(&m, a, -795.0, -220.0, -19.0),
                R,
            )
            .expect("divider blocks bay-to-bay");
        assert!(local_normal(&m, a, &across).distance(Vec3::X) < 1e-4);
        let divider_flank = m
            .sweep_hulls(
                at(&m, a, -630.0, -400.0, -19.0),
                at(&m, a, -630.0, -200.0, -19.0),
                R,
            )
            .expect("divider flank is solid");
        assert!(local_normal(&m, a, &divider_flank).distance(-Vec3::Y) < 1e-4);
        for (x, y, z) in [
            (0.0, -100.0, 100.0),
            (-145.0, -100.0, 100.0),
            (0.0, -160.0, 100.0),
            (0.0, -40.0, 100.0),
            (0.0, -100.0, 147.0),
        ] {
            let p = at(&m, a, x, y, z);
            assert!(
                m.sweep_hulls(p, p, R).is_none(),
                "old dorsal hangar box still present at ({x},{y},{z})"
            );
        }
        let deck = m
            .sweep_hulls(
                at(&m, a, 0.0, -100.0, 150.0),
                at(&m, a, 0.0, -100.0, 20.0),
                R,
            )
            .expect("dorsal deck sealed");
        assert!(local_normal(&m, a, &deck).distance(Vec3::Z) < 1e-4);
    }

    #[test]
    fn every_human_spawn_exits_laterally_with_camera_margin() {
        let m = map();
        let margin = 6.0;
        let clear_x = m.aurora_hangar_clear_x();
        assert_eq!(m.aurora_launch_direction(), [-1.0, 0.0, 0.0]);
        assert!((clear_x - m.aurora_to_server([0.0, -350.0, 0.0]).x).abs() < 1e-4);
        for n in 0..256 {
            let start = m.hull_data(Hull::Aurora).to_local(m.human_spawn(n));
            let end = Vec3::new(start.x, -1400.0, start.z);
            let hit = m.sweep_hulls(
                m.hull_data(Hull::Aurora).to_server(start),
                m.hull_data(Hull::Aurora).to_server(end),
                R + margin,
            );
            assert!(hit.is_none(), "spawn {n} blocked: {hit:?}");
            let past_mouth = m
                .hull_data(Hull::Aurora)
                .to_server(Vec3::new(start.x, -360.0, start.z));
            assert!(past_mouth.x < clear_x, "spawn {n} clear_x");
        }
    }

    #[test]
    fn fast_ships_cannot_tunnel_thin_walls() {
        let m = map();
        let a = Hull::Aurora;
        let hit = m.sweep_hulls(
            at(&m, a, -465.0, -400.0, -19.0),
            at(&m, a, -465.0, 100.0, -19.0),
            R,
        );
        assert!(hit.is_some());
        let side = m.sweep_hulls(
            at(&m, a, -465.0, -220.0, -19.0),
            at(&m, a, -795.0, -220.0, -19.0),
            R,
        );
        assert!(local_normal(&m, a, &side.expect("divider wall")).distance(Vec3::X) < 1e-4);
    }

    #[test]
    fn separation_ejects_from_inside_and_is_stable_outside() {
        let m = map();
        let a = Hull::Aurora;
        for inside in [
            at(&m, a, -630.0, -220.0, -19.0),
            at(&m, a, -800.0, -150.0, 80.0),
        ] {
            let out = m.separate_from_hulls(inside, R);
            assert!(m.sweep_hulls(out, out, R).is_none(), "{inside}");
            assert_eq!(m.separate_from_hulls(out, R), out);
        }
    }

    #[test]
    fn deep_penetration_exits_along_the_shortest_axis_without_oscillating() {
        let m = map();
        let a = Hull::Aurora;
        for (x, y, z) in [
            (500.0, 0.0, -20.0),
            (500.0, 0.0, 17.6),
            (-100.0, -100.0, 30.0),
            (140.0, -158.25, 40.0),
            (-900.0, 100.0, 55.5),
        ] {
            let inside = at(&m, a, x, y, z);
            assert!(m.hull_penetration(inside.to_array(), R) > 0.0);
            let out = m.separate_from_hulls(inside, R);
            assert!(m.sweep_hulls(out, out, R).is_none(), "{inside}");
            assert_eq!(m.separate_from_hulls(out, R), out);
        }
    }

    #[test]
    fn exported_v8_has_no_sunken_dock_or_gantry_beyond_the_hangar() {
        let m = map();
        let a = Hull::Aurora;
        for (x, y, z) in [
            (300.0, -100.0, 70.0),
            (320.0, -60.0, 80.0),
            (370.0, -100.0, 75.0),
        ] {
            let p = at(&m, a, x, y, z);
            assert!(m.sweep_hulls(p, p, R).is_none(), "({x},{y},{z})");
        }
        let (from, to) = (
            at(&m, a, 300.0, -100.0, 140.0),
            at(&m, a, 300.0, -100.0, 20.0),
        );
        let hit = m.sweep_hulls(from, to, R).expect("deck is solid");
        assert!(local_normal(&m, a, &hit).distance(Vec3::Z) < 1e-4);
        assert!(hit.t > 0.5 && hit.t < 0.7, "{}", hit.t);
    }

    #[test]
    fn skimming_the_flank_reports_no_end_face_normal() {
        let m = map();
        let a = Hull::Aurora;
        let (from, to) = (
            at(&m, a, -700.0, 283.0, -20.0),
            at(&m, a, -900.0, 283.0, -20.0),
        );
        let hit = m.sweep_hulls(from, to, R).expect("graze");
        let n = local_normal(&m, a, &hit);
        assert!(n.x.abs() < 1e-4, "seam produced an end-face normal {n}");
    }

    #[test]
    fn sphere_proxies_are_not_used_for_hull_flight() {
        let m = map();
        let p = at(&m, Hull::Aurora, 1200.0, 100.0, -130.0);
        assert!(clearance(p, m.obstacles()) < 0.0);
        assert!(m.sweep_hulls(p, p, R).is_none());
    }

    #[test]
    fn every_spawn_slot_is_in_the_hangar_zone_with_a_clear_launch_ray() {
        let m = map();
        for (team, slots) in [(1u8, 256usize), (2, 156)] {
            let dir = Vec3::from(m.launch_direction(team));
            for slot in 0..slots {
                let spawn = m.carrier_spawn(team, slot);
                assert!(m.is_in_hangar_zone(spawn), "team {team} slot {slot}");
                let end = (Vec3::from(spawn) + dir * 200.0).to_array();
                assert!(
                    m.raycast_hulls(spawn, end).is_none(),
                    "team {team} slot {slot}"
                );
            }
        }
    }

    #[test]
    fn hangar_zone_covers_inner_surfaces_but_not_the_outer_hull() {
        let m = map();
        let a = Hull::Aurora;
        for bay_x in [-465.0, -795.0] {
            let inside = at(&m, a, bay_x, -220.0, -19.0);
            for to in [
                at(&m, a, bay_x - 200.0, -220.0, -19.0),
                at(&m, a, bay_x + 200.0, -220.0, -19.0),
                at(&m, a, bay_x, 0.0, -19.0),
                at(&m, a, bay_x, -220.0, 200.0),
                at(&m, a, bay_x, -220.0, -200.0),
            ] {
                let hit = m
                    .raycast_hulls(inside.to_array(), to.to_array())
                    .expect("hangar surface");
                assert_eq!(hit.hull, a);
                let at_hit = inside + (to - inside) * hit.t;
                assert!(m.is_in_hangar_zone(at_hit.to_array()), "{bay_x} {at_hit}");
            }
        }
        assert!(!m.is_in_hangar_zone(at(&m, a, -630.0, -220.0, -19.0).to_array()));
        assert!(!m.is_in_hangar_zone(at(&m, a, -630.0, -300.0, -19.0).to_array()));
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
                at(&m, hull, from[0], from[1], from[2]),
                at(&m, hull, to[0], to[1], to[2]),
            );
            let hit = m
                .raycast_hulls(f.to_array(), t.to_array())
                .unwrap_or_else(|| panic!("outer hull {hull:?} {from:?}"));
            assert_eq!(hit.hull, hull);
            assert!(
                !m.is_in_hangar_zone((f + (t - f) * hit.t).to_array()),
                "{hull:?} {from:?}"
            );
        }
    }

    #[test]
    fn zero_radius_ray_keeps_exact_normals_on_hangar_bay_surfaces() {
        let m = map();
        let a = Hull::Aurora;
        for bay_x in [-465.0, -795.0] {
            let from = at(&m, a, bay_x, -220.0, -19.0);
            for (to, expected) in [
                ((bay_x - 200.0, -220.0, -19.0), Vec3::X),
                ((bay_x + 200.0, -220.0, -19.0), -Vec3::X),
                ((bay_x, 0.0, -19.0), -Vec3::Y),
                ((bay_x, -220.0, -200.0), Vec3::Z),
                ((bay_x, -220.0, 200.0), -Vec3::Z),
            ] {
                let to = at(&m, a, to.0, to.1, to.2);
                let hit = m
                    .raycast_hulls(from.to_array(), to.to_array())
                    .expect("bay surface");
                assert!(
                    local_normal(&m, a, &hit).distance(expected) < 1e-4,
                    "{bay_x} {expected}"
                );
            }
        }
    }

    #[test]
    fn aurora_rearm_points_are_clear_outside_mouths_and_within_180m_of_anchors() {
        let m = map();
        assert_eq!(m.carrier_rearm_point(1), m.aurora_rearm_point(0));
        let clear_x = m.aurora_hangar_clear_x();
        for slot in [0u32, 1, 2, 3] {
            let rearm = m.aurora_rearm_point(slot);
            let anchor = m.human_spawn(slot & 1);
            assert!(rearm[0] < clear_x, "slot {slot} not past clear_x");
            assert_eq!(
                m.hull_penetration(rearm, 30.0),
                0.0,
                "slot {slot} rearm penetrates hull at probe radius"
            );
            assert!(
                Vec3::from(rearm).distance(anchor) < 180.0,
                "slot {slot} rearm beyond 180 m of anchor"
            );
            assert!(m.is_in_team_resupply_zone(1, Vec3::from(rearm), 180.0));
        }
        assert_ne!(m.aurora_rearm_point(0), m.aurora_rearm_point(1));
        let divider_outside = m.aurora_to_server([-630.0, -360.0, -19.0]);
        assert!(!m.is_in_team_resupply_zone(1, divider_outside, 180.0));
    }

    #[test]
    fn landed_pads_rest_on_floor_clear_of_hull_and_launch_cleanly() {
        let m = map();
        for (team, count) in [(1u8, 32u32), (2u8, 24u32)] {
            let hull = m.hull_of_team(team);
            let data = m.hull_data(hull);
            let launch_dir = Vec3::from(m.launch_direction(team));
            let pads: Vec<Vec3> = (0..count).map(|pid| m.landed_pad(team, pid)).collect();
            for (pid, &pad) in pads.iter().enumerate() {
                assert!(
                    m.is_in_interior_footprint(team, pad),
                    "team {team} pad {pid} outside interior footprint"
                );
                assert_eq!(
                    m.hull_penetration(pad.to_array(), R),
                    0.0,
                    "team {team} pad {pid} penetrates hull"
                );
                let down_end = pad - Vec3::Y * 40.0;
                let floor_hit = m
                    .raycast_hulls(pad.to_array(), down_end.to_array())
                    .unwrap_or_else(|| panic!("team {team} pad {pid} has no floor below"));
                assert_eq!(floor_hit.hull, hull);
                let hit_pos = pad.lerp(down_end, floor_hit.t);
                let local_hit_z = data.to_local(hit_pos).z;
                let pad_local_z = data.to_local(pad).z;
                assert!(
                    ((pad_local_z - local_hit_z) - PAD_HEIGHT_ABOVE_FLOOR).abs() < 0.1,
                    "team {team} pad {pid} height above floor {} != {PAD_HEIGHT_ABOVE_FLOOR}",
                    pad_local_z - local_hit_z
                );
                if hull == Hull::Aurora {
                    assert!((local_hit_z - AURORA_HANGAR_Z.0 as f32).abs() < 0.1);
                }
                let launch_end = pad + launch_dir * 400.0;
                assert!(
                    m.sweep_hulls(pad, launch_end, R).is_none(),
                    "team {team} pad {pid} launch path blocked"
                );
            }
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
        let m = map();
        for hull in [Hull::Aurora, Hull::Bastion] {
            let anchors = m.subsystem_anchors(hull);
            let origin = m.carrier_origin(hull);
            let data = m.hull_data(hull);
            let starboard = data.dir_to_server(Vec3::Y);
            let aft = data.dir_to_server(-Vec3::X);
            assert_eq!(anchors.len(), SUBSYSTEM_ANCHOR_COUNT);

            let outer = &anchors[..OUTER_ANCHOR_COUNT];
            for (i, &(pos, normal)) in outer.iter().enumerate() {
                assert!(
                    !m.is_in_hangar_zone(pos.to_array()),
                    "{hull:?} outer anchor {i} inside hangar zone"
                );
                assert!(
                    m.raycast_hulls(pos.to_array(), (pos + normal * 300.0).to_array())
                        .is_none(),
                    "{hull:?} outer anchor {i} outward ray blocked"
                );
                let pivot = pos + normal * TURRET_PIVOT_LIFT;
                assert!(
                    m.raycast_hulls(pivot.to_array(), (pivot + normal * 300.0).to_array())
                        .is_none(),
                    "{hull:?} outer anchor {i} pivot outward ray blocked"
                );
                let found = m
                    .outer_mount_normal(pos)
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
            assert!(
                m.outer_mount_normal(anchors[ANCHOR_CORE].0).is_none(),
                "{hull:?} core must not match outer_mount_normal"
            );
            assert!(m.outer_mount_normal(Vec3::new(1e5, 1e5, 1e5)).is_none());

            let check_flank_wall = |pos: Vec3, side: f32, label: &str| {
                let local = data.to_local(pos);
                let (lx, lz) = (local.x, local.z);
                let probe_y = |z_probe: f32| {
                    let from = data.to_server(Vec3::new(lx, 3000.0 * side, z_probe));
                    let to = data.to_server(Vec3::new(lx, 0.0, z_probe));
                    let hit = m
                        .raycast_hulls(from.to_array(), to.to_array())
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
                        "Bastion {label} x={lx} too close to hangar {BASTION_BAY_X:?}"
                    );
                }
            };
            for (idx, &(pos, normal)) in anchors[ANCHOR_SHIELDS].iter().enumerate() {
                let expected_side = if idx == 0 { 1.0 } else { -1.0 };
                let expected_normal = starboard * expected_side;
                assert!(
                    normal.y.abs() < 1e-4 && normal.distance(expected_normal) < 1e-4,
                    "{hull:?} shield gen {idx} normal {normal} expected {expected_normal}"
                );
                assert!(
                    (pos - origin).dot(expected_normal) > 100.0,
                    "{hull:?} shield gen {idx} not outboard on expected flank"
                );
                check_flank_wall(pos, expected_side, &format!("shield gen {idx}"));
            }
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
            for (idx, &(pos, normal)) in anchors[ANCHOR_VENTRAL_TURRETS].iter().enumerate() {
                assert!(
                    normal.distance(-Vec3::Y) < 1e-4,
                    "{hull:?} ventral {idx} normal {normal}"
                );
                assert!(pos.y < origin.y, "{hull:?} ventral {idx} not below origin");
            }
            for (idx, &(pos, normal)) in anchors[ANCHOR_FLANK_TURRETS].iter().enumerate() {
                let side = if normal.dot(starboard) > 0.0 {
                    1.0
                } else {
                    -1.0
                };
                let expected_normal = starboard * side;
                assert!(
                    normal.y.abs() < 1e-4 && normal.distance(expected_normal) < 1e-4,
                    "{hull:?} flank turret {idx} normal {normal} expected {expected_normal}"
                );
                assert!(
                    (pos - origin).dot(expected_normal) > 100.0,
                    "{hull:?} flank turret {idx} not outboard on expected flank"
                );
                check_flank_wall(pos, side, &format!("flank turret {idx}"));
            }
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
    fn map_asteroids_clear_carrier_hulls_and_bay_mouth_corridors() {
        let m = map();
        let asteroids: Vec<&Obstacle> = m.obstacles().iter().filter(|o| !o.is_station).collect();
        assert_eq!(asteroids.len(), 16);
        let bays = [
            (
                Hull::Aurora,
                m.aurora_to_server([-465.0, -350.0, -10.0]),
                m.hull_data(Hull::Aurora).dir_to_server(Vec3::NEG_Y),
            ),
            (
                Hull::Aurora,
                m.aurora_to_server([-795.0, -350.0, -10.0]),
                m.hull_data(Hull::Aurora).dir_to_server(Vec3::NEG_Y),
            ),
            (
                Hull::Bastion,
                m.bastion_to_server([310.0, 0.0, -10.0]),
                m.hull_data(Hull::Bastion).dir_to_server(Vec3::X),
            ),
        ];
        for (idx, a) in asteroids.iter().enumerate() {
            let center = Vec3::from(a.center);
            assert_eq!(
                m.separate_from_hulls(center, a.radius),
                center,
                "asteroid {idx} intersects a carrier hull"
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
                    "asteroid {idx} blocks {hull:?} bay mouth corridor"
                );
            }
        }
    }
}
