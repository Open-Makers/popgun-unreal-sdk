//! Generates the 4-deck pirate galleon collision map (`blacktide.pgmap`).
//!
//! Decks:
//! - Deck 0 (`y = -3.2`): Orlop & Lower Hold (Ship's Brig, Powder Magazine, Rum/Cargo Hold)
//! - Deck 1 (`y =  0.0`): Gun Deck (Broadside Battery w/ open gunports, Armory, Crew Mess)
//! - Deck 2 (`y =  3.6`): Main Weather Deck + Kambuz (Galley) & Captain's Great Cabin
//! - Deck 3 (`y =  6.2`): Forecastle (`-Z`) & Quarterdeck (`+Z`, Grand Ship's Helm)
//!
//! Run with:
//! `cargo run -p rules-fps --example gen_blacktide_map`

use std::path::PathBuf;

use rules_fps::SpawnPoint;
use rules_fps::pgmap::{PgMap, TriggerVolume};

struct MeshBuilder {
    vertices: Vec<[f32; 3]>,
    indices: Vec<[u32; 3]>,
}

impl MeshBuilder {
    fn new() -> Self {
        Self {
            vertices: Vec::new(),
            indices: Vec::new(),
        }
    }

    fn push_quad(&mut self, a: [f32; 3], b: [f32; 3], c: [f32; 3], d: [f32; 3]) {
        let base = self.vertices.len() as u32;
        self.vertices.extend_from_slice(&[a, b, c, d]);
        self.indices.push([base, base + 1, base + 2]);
        self.indices.push([base, base + 2, base + 3]);
    }

    /// Solid axis-aligned box with outward-facing CCW triangles.
    fn add_box(&mut self, min: [f32; 3], max: [f32; 3]) {
        let [x0, y0, z0] = min;
        let [x1, y1, z1] = max;
        // +Y top
        self.push_quad([x0, y1, z1], [x1, y1, z1], [x1, y1, z0], [x0, y1, z0]);
        // -Y bottom
        self.push_quad([x0, y0, z0], [x1, y0, z0], [x1, y0, z1], [x0, y0, z1]);
        // +Z front
        self.push_quad([x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1]);
        // -Z back
        self.push_quad([x1, y0, z0], [x0, y0, z0], [x0, y1, z0], [x1, y1, z0]);
        // +X right
        self.push_quad([x1, y0, z1], [x1, y0, z0], [x1, y1, z0], [x1, y1, z1]);
        // -X left
        self.push_quad([x0, y0, z0], [x0, y0, z1], [x0, y1, z1], [x0, y1, z0]);
    }

    /// Wall slab normal to X (`[x0..x1] x [y0..y1] x [z0..z1]`) with sorted `(za, zb, ya, yb)`
    /// door/window openings so hitscan rays and players pass through real apertures.
    #[allow(clippy::too_many_arguments)]
    fn add_wall_x_openings(
        &mut self,
        x0: f32,
        x1: f32,
        y0: f32,
        y1: f32,
        z0: f32,
        z1: f32,
        openings: &[(f32, f32, f32, f32)],
    ) {
        let mut cur = z0;
        for &(za, zb, ya, yb) in openings {
            assert!(
                za >= cur - 1e-4 && zb > za && zb <= z1 + 1e-4,
                "invalid X-wall opening"
            );
            if za > cur + 1e-3 {
                self.add_box([x0, y0, cur], [x1, y1, za]);
            }
            if ya > y0 + 1e-3 {
                self.add_box([x0, y0, za], [x1, ya, zb]);
            }
            if yb < y1 - 1e-3 {
                self.add_box([x0, yb, za], [x1, y1, zb]);
            }
            cur = zb;
        }
        if z1 > cur + 1e-3 {
            self.add_box([x0, y0, cur], [x1, y1, z1]);
        }
    }

    /// Wall slab normal to Z (`[x0..x1] x [y0..y1] x [z0..z1]`) with sorted `(xa, xb, ya, yb)`
    /// door/window openings.
    #[allow(clippy::too_many_arguments)]
    fn add_wall_z_openings(
        &mut self,
        z0: f32,
        z1: f32,
        y0: f32,
        y1: f32,
        x0: f32,
        x1: f32,
        openings: &[(f32, f32, f32, f32)],
    ) {
        let mut cur = x0;
        for &(xa, xb, ya, yb) in openings {
            assert!(
                xa >= cur - 1e-4 && xb > xa && xb <= x1 + 1e-4,
                "invalid Z-wall opening"
            );
            if xa > cur + 1e-3 {
                self.add_box([cur, y0, z0], [xa, y1, z1]);
            }
            if ya > y0 + 1e-3 {
                self.add_box([xa, y0, z0], [xb, ya, z1]);
            }
            if yb < y1 - 1e-3 {
                self.add_box([xa, yb, z0], [xb, y1, z1]);
            }
            cur = xb;
        }
        if x1 > cur + 1e-3 {
            self.add_box([cur, y0, z0], [x1, y1, z1]);
        }
    }

    /// Walkable ramp ascending along Z from `(z_low, y_low)` to `(z_high, y_high)`.
    fn add_ramp_z(&mut self, x0: f32, x1: f32, z_low: f32, y_low: f32, z_high: f32, y_high: f32) {
        let thick = 0.25;
        let (a, b, c, d) = if z_high < z_low {
            // Ascending toward -Z: top normal must point (+Y, +Z) -> CCW from above.
            (
                [x0, y_low, z_low],
                [x1, y_low, z_low],
                [x1, y_high, z_high],
                [x0, y_high, z_high],
            )
        } else {
            // Ascending toward +Z: top normal must point (+Y, -Z) -> CCW from above.
            (
                [x0, y_high, z_high],
                [x1, y_high, z_high],
                [x1, y_low, z_low],
                [x0, y_low, z_low],
            )
        };
        // Top walkable surface
        self.push_quad(a, b, c, d);
        // Underside slab so bullets cannot pass through from underneath
        let a2 = [a[0], a[1] - thick, a[2]];
        let b2 = [b[0], b[1] - thick, b[2]];
        let c2 = [c[0], c[1] - thick, c[2]];
        let d2 = [d[0], d[1] - thick, d[2]];
        self.push_quad(d2, c2, b2, a2);
        // Side skirts
        self.push_quad(a2, a, d, d2);
        self.push_quad(b, b2, c2, c);
    }
}

/// Crew hammock anchors `(x, z)` in 4 berthing bays between Gun Deck beam pairs.
const HAMMOCKS: [(f32, f32); 8] = [
    (-6.05, -15.30),
    (-4.75, -15.30),
    (6.05, -5.30),
    (4.75, -5.30),
    (-6.05, 5.30),
    (-4.75, 5.30),
    (6.05, 15.30),
    (4.75, 15.30),
];

fn build_blacktide_map() -> PgMap {
    let mut m = MeshBuilder::new();

    // =========================================================================
    // Deck 0: Orlop & Lower Hold (y = -3.2, slab y = -3.45..-3.20)
    // =========================================================================
    m.add_box([-7.5, -3.45, -18.0], [7.5, -3.20, 18.0]);

    // Watertight lower hull walls (y = -3.55..0.0)
    m.add_box([-8.1, -3.55, -18.6], [-7.5, 0.0, 18.6]);
    m.add_box([7.5, -3.55, -18.6], [8.1, 0.0, 18.6]);
    m.add_box([-7.5, -3.55, -18.6], [7.5, 0.0, -18.0]);
    m.add_box([-7.5, -3.55, 18.0], [7.5, 0.0, 18.6]);

    // Room: Ship's Brig / Karcer (Bow Port, x in [-7.5, -1.8], z in [-18.0, -12.6])
    // Barred openings are < 0.72m wide so players cannot squeeze between bars, while bullets pass through.
    m.add_wall_z_openings(
        -12.75,
        -12.55,
        -3.20,
        -0.25,
        -7.5,
        -1.8,
        &[
            (-6.80, -6.12, -2.15, -0.85),
            (-5.98, -5.30, -2.15, -0.85),
            (-5.16, -4.48, -2.15, -0.85),
            (-4.34, -3.66, -2.15, -0.85),
            (-3.52, -2.84, -2.15, -0.85),
        ],
    );
    m.add_wall_x_openings(
        -1.95,
        -1.75,
        -3.20,
        -0.25,
        -18.0,
        -12.55,
        &[
            (-17.30, -16.62, -2.15, -0.85),
            (-16.48, -15.80, -2.15, -0.85),
            (-15.40, -13.60, -3.20, -0.85), // Open iron-gate cell doorway
        ],
    );
    // Solid forged-iron window bars + horizontal crossbar (y = -1.12) per 0.68 m slot
    for &slot_center in &[-6.46_f32, -5.64, -4.82, -4.00, -3.18] {
        for dx in [-0.17_f32, 0.17] {
            let bx = slot_center + dx;
            m.add_box([bx - 0.025, -2.15, -12.675], [bx + 0.025, -0.85, -12.625]);
        }
        m.add_box(
            [slot_center - 0.34, -1.15, -12.69],
            [slot_center + 0.34, -1.09, -12.61],
        );
    }
    for &slot_center in &[-16.96_f32, -16.14] {
        for dz in [-0.17_f32, 0.17] {
            let bz = slot_center + dz;
            m.add_box([-1.875, -2.15, bz - 0.025], [-1.825, -0.85, bz + 0.025]);
        }
        m.add_box(
            [-1.89, -1.15, slot_center - 0.34],
            [-1.81, -1.09, slot_center + 0.34],
        );
    }
    // Swung-open iron brig gate leaf hugging the doorway jamb (doorway keeps 1.80 m clear)
    m.add_box([-1.75, -3.20, -13.60], [-0.76, -0.86, -13.52]);
    m.add_box([-7.3, -3.20, -17.7], [-5.4, -2.65, -15.6]); // Prisoner wooden bunk

    // Room: Powder Magazine / Prochownia (Stern Starboard, x in [1.8, 7.5], z in [12.6, 18.0])
    m.add_wall_z_openings(
        12.55,
        12.75,
        -3.20,
        -0.25,
        1.8,
        7.5,
        &[
            (2.60, 4.10, -2.10, -1.05), // Shootable lantern pass-through window A
            (4.80, 6.30, -2.10, -1.05), // Shootable lantern pass-through window B
        ],
    );
    m.add_wall_x_openings(
        1.75,
        1.95,
        -3.20,
        -0.25,
        12.55,
        18.0,
        &[(13.60, 15.40, -3.20, -0.85)], // Open magazine doorway
    );
    m.add_box([1.95, -3.18, 15.40], [2.85, -1.10, 15.50]); // Swung-open magazine door leaf
    m.add_box([5.5, -3.20, 15.2], [7.2, -1.95, 17.6]); // Powder keg rack

    // Central Rum & Cargo Hold cover casks/crates
    for &(cx, cz) in &[(-4.8_f32, -4.2_f32), (4.8, 4.8), (-5.2, 3.0), (5.2, -4.2)] {
        m.add_box([cx - 0.85, -3.20, cz - 0.85], [cx + 0.85, -1.85, cz + 0.85]);
    }

    // =========================================================================
    // Deck 1: Gun Deck (y = 0.0, slab y = -0.25..0.00)
    // =========================================================================
    // Partitioned around 2 Orlop stairwells and 1 starboard midships cargo hatch:
    //   Starboard fore Orlop stairs: x in [2.0, 4.2], z in [-12.2, -6.2]
    //   Midships cargo hatch:        x in [1.8, 4.2], z in [-1.2, 1.2]
    //   Port aft Orlop stairs:       x in [-4.2, -2.0], z in [6.2, 12.2]
    let d1_lo = -0.25;
    let d1_hi = 0.00;
    m.add_box([-7.5, d1_lo, -18.0], [7.5, d1_hi, -12.2]);
    m.add_box([-7.5, d1_lo, -12.2], [2.0, d1_hi, -6.2]);
    m.add_box([4.2, d1_lo, -12.2], [7.5, d1_hi, -6.2]);
    m.add_box([-7.5, d1_lo, -6.2], [7.5, d1_hi, -1.2]);
    m.add_box([-7.5, d1_lo, -1.2], [1.8, d1_hi, 1.2]);
    m.add_box([4.2, d1_lo, -1.2], [7.5, d1_hi, 1.2]);
    m.add_box([-7.5, d1_lo, 1.2], [7.5, d1_hi, 6.2]);
    m.add_box([-7.5, d1_lo, 6.2], [-4.2, d1_hi, 12.2]);
    m.add_box([-2.0, d1_lo, 6.2], [7.5, d1_hi, 12.2]);
    m.add_box([-7.5, d1_lo, 12.2], [7.5, d1_hi, 18.0]);

    // Deck 0 <-> Deck 1 staircases (~28 deg walkable ramps)
    m.add_ramp_z(2.05, 4.15, -12.2, -3.2, -6.2, 0.0);
    m.add_ramp_z(-4.15, -2.05, 12.2, -3.2, 6.2, 0.0);

    // Gun Deck hull walls (y = 0.0..3.6) with real shootable broadside gunports (0.70m high < 1.8m capsule)
    let gunports = [
        (-10.55, -9.45, 0.85, 1.55),
        (-0.55, 0.55, 0.85, 1.55),
        (9.45, 10.55, 0.85, 1.55),
    ];
    m.add_wall_x_openings(-8.1, -7.5, 0.0, 3.6, -18.6, 18.6, &gunports);
    m.add_wall_x_openings(7.5, 8.1, 0.0, 3.6, -18.6, 18.6, &gunports);
    m.add_box([-7.5, 0.0, -18.6], [7.5, 3.6, -18.0]);
    m.add_box([-7.5, 0.0, 18.0], [7.5, 3.6, 18.6]);

    // Deck 1 cannon carriages (3 port, 3 starboard)
    for &z in &[-10.0_f32, 0.0, 10.0] {
        m.add_box([-7.2, 0.0, z - 0.7], [-5.5, 1.15, z + 0.7]);
        m.add_box([5.5, 0.0, z - 0.7], [7.2, 1.15, z + 0.7]);
    }
    // Deck 1 cargo crate cover (clear of Orlop stairwells)
    for &(cx, cz) in &[(-2.8_f32, -4.5_f32), (2.8, 4.5), (-2.8, -10.8), (2.8, 10.8)] {
        m.add_box([cx - 0.85, 0.0, cz - 0.85], [cx + 0.85, 1.35, cz + 0.85]);
    }

    // Room: Armory & Surgeon's Berth / Zbrojownia (Gun Deck Bow Starboard, x in [0.8, 7.5], z in [-18.0, -13.6])
    m.add_wall_z_openings(
        -13.70,
        -13.50,
        0.0,
        3.35,
        0.8,
        7.5,
        &[
            (1.80, 3.60, 0.0, 2.45),  // Open doorway
            (4.40, 6.50, 1.05, 2.05), // Shootable interior window
        ],
    );
    m.add_wall_x_openings(
        0.70,
        0.90,
        0.0,
        3.35,
        -18.0,
        -13.50,
        &[(-16.80, -14.80, 1.05, 2.05)], // Shootable side window
    );
    m.add_box([3.60, 0.05, -14.60], [3.70, 2.40, -13.70]); // Swung-open armory door leaf
    m.add_box([4.8, 0.0, -17.5], [7.1, 0.95, -15.8]); // Surgeon table & chest

    // Room: Crew Mess / Kubryk (Gun Deck Stern Port, x in [-7.5, -0.8], z in [13.6, 18.0])
    m.add_wall_z_openings(
        13.50,
        13.70,
        0.0,
        3.35,
        -7.5,
        -0.8,
        &[
            (-6.50, -4.40, 1.05, 2.05), // Shootable interior window
            (-3.60, -1.80, 0.0, 2.45),  // Open doorway
        ],
    );
    m.add_wall_x_openings(
        -0.90,
        -0.70,
        0.0,
        3.35,
        13.50,
        18.0,
        &[(14.80, 16.80, 1.05, 2.05)], // Shootable side window
    );
    m.add_box([-1.80, 0.05, 13.70], [-1.70, 2.40, 14.60]); // Swung-open crew mess door leaf
    m.add_box([-6.2, 0.0, 15.2], [-3.2, 0.88, 17.2]); // Trestle mess table

    // Hammock cradles slung at shoulder height (y 1.44..1.68) in 4 berthing bays
    for &(hx, hz) in &HAMMOCKS {
        m.add_box([hx - 0.34, 1.44, hz - 0.86], [hx + 0.34, 1.68, hz + 0.86]);
    }

    // Foremast & Mainmast running from Orlop (-3.2) through all decks
    m.add_box([-0.7, -3.2, -9.7], [0.7, 14.0, -8.3]);
    m.add_box([-0.75, -3.2, 2.25], [0.75, 16.0, 3.75]);

    // =========================================================================
    // Deck 2: Main Weather Deck (y = 3.6, slab y = 3.35..3.60)
    // =========================================================================
    let d2_lo = 3.35;
    let d2_hi = 3.60;
    m.add_box([-7.5, d2_lo, -18.0], [7.5, d2_hi, -14.0]); // Bow strip
    m.add_box([-7.5, d2_lo, -14.0], [-6.8, d2_hi, -7.0]); // Port margin beside fore stairs
    m.add_box([-4.2, d2_lo, -14.0], [7.5, d2_hi, -7.0]); // Center+starboard beside fore stairs
    m.add_box([-7.5, d2_lo, -7.0], [7.5, d2_hi, -4.5]); // Between fore stairs and fore hatch
    m.add_box([-7.5, d2_lo, -4.5], [-1.6, d2_hi, -1.5]); // Port beside fore hatch
    m.add_box([1.6, d2_lo, -4.5], [7.5, d2_hi, -1.5]); // Starboard beside fore hatch
    m.add_box([-7.5, d2_lo, -1.5], [7.5, d2_hi, 6.5]); // Midships waist
    m.add_box([-7.5, d2_lo, 6.5], [-1.6, d2_hi, 7.0]); // Aft hatch fore-port lip
    m.add_box([1.6, d2_lo, 6.5], [7.5, d2_hi, 7.0]); // Aft hatch fore-starboard lip
    m.add_box([-7.5, d2_lo, 7.0], [-1.6, d2_hi, 9.5]); // Port beside aft hatch
    m.add_box([1.6, d2_lo, 7.0], [4.2, d2_hi, 9.5]); // Mid between aft hatch and starboard stairs
    m.add_box([6.8, d2_lo, 7.0], [7.5, d2_hi, 9.5]); // Outer starboard margin
    m.add_box([-7.5, d2_lo, 9.5], [4.2, d2_hi, 14.0]); // Port+center beside starboard stairs
    m.add_box([6.8, d2_lo, 9.5], [7.5, d2_hi, 14.0]); // Outer starboard margin aft
    m.add_box([-7.5, d2_lo, 14.0], [7.5, d2_hi, 18.0]); // Stern strip

    // Deck 1 -> Deck 2 staircases (smooth ~27 deg walkable ramps)
    m.add_ramp_z(-6.75, -4.25, -7.0, 0.0, -14.0, 3.6);
    m.add_ramp_z(4.25, 6.75, 7.0, 0.0, 14.0, 3.6);

    // Companionway hoods over both Gun Deck stairwells: side coamings, closed gun-deck-end wall, roof
    for &(sx0, sx1, z0, z1) in &[
        (-6.96_f32, -4.04_f32, -14.0_f32, -6.84_f32),
        (4.04, 6.96, 6.84, 14.0),
    ] {
        m.add_box([sx0, 3.6, z0], [sx0 + 0.16, 5.85, z1]);
        m.add_box([sx1 - 0.16, 3.6, z0], [sx1, 5.85, z1]);
    }
    m.add_box([-6.96, 3.6, -7.00], [-4.04, 5.85, -6.84]); // Fore port hood back wall
    m.add_box([4.04, 3.6, 6.84], [6.96, 5.85, 7.00]); // Aft starboard hood back wall
    m.add_box([-6.96, 5.85, -13.6], [-4.04, 6.00, -6.84]); // Fore port hood roof
    m.add_box([4.04, 5.85, 6.84], [6.96, 6.00, 13.6]); // Aft starboard hood roof

    // Deck 2 perimeter bulwarks & exterior deckhouse hull walls:
    // Full 2.2m anti-overboard height on open Main Deck, with capsule-proof shootable windows
    // in the Forecastle Kambuz (starboard) and Quarterdeck Great Cabin (port + stern transom).
    m.add_wall_x_openings(
        -8.1,
        -7.5,
        3.6,
        5.95,
        -18.6,
        18.6,
        &[
            (14.40, 15.12, 4.50, 5.45), // Port quarter gallery window A
            (15.88, 16.60, 4.50, 5.45), // Port quarter gallery window B
        ],
    );
    m.add_wall_x_openings(
        7.5,
        8.1,
        3.6,
        5.95,
        -18.6,
        18.6,
        &[
            (-16.40, -15.68, 4.60, 5.45), // Starboard galley window A
            (-15.52, -14.80, 4.60, 5.45), // Starboard galley window B
        ],
    );
    m.add_box([-7.5, 3.6, -18.6], [7.5, 5.95, -18.0]);
    // Stern transom wall with 5 shootable gallery windows (< 0.75m wide x 0.95m tall -> capsule-proof!)
    m.add_wall_z_openings(
        18.0,
        18.6,
        3.6,
        5.95,
        -7.5,
        7.5,
        &[
            (-5.80, -5.08, 4.50, 5.45),
            (-3.80, -3.08, 4.50, 5.45),
            (-1.36, -0.64, 4.50, 5.45),
            (0.64, 1.36, 4.50, 5.45),
            (3.08, 3.80, 4.50, 5.45),
        ],
    );

    // Room: Ship's Galley / Kambuz (Under Forecastle, x in [-3.6, 7.5], z in [-18.0, -13.4])
    m.add_wall_z_openings(
        -13.50,
        -13.30,
        3.6,
        5.95,
        -3.6,
        7.5,
        &[
            (-2.80, -0.60, 4.55, 5.45), // Shootable galley serving window
            (0.20, 2.00, 3.6, 5.45),    // Open galley front doorway
            (2.80, 4.60, 4.55, 5.45),   // Shootable starboard galley window
        ],
    );
    m.add_wall_x_openings(
        -3.70,
        -3.50,
        3.6,
        5.95,
        -18.0,
        -13.30,
        &[(-16.60, -15.00, 3.6, 5.45)], // Side doorway from port fore stairs
    );
    m.add_box([2.00, 3.64, -14.40], [2.10, 5.44, -13.50]); // Swung-open galley door leaf
    m.add_box([4.6, 3.6, -17.8], [7.2, 4.85, -15.6]); // Brick galley hearth & stove
    m.add_box([-0.8, 3.6, -17.6], [2.4, 4.48, -16.3]); // Cook's butcher prep table

    // Room: Captain's Great Cabin / Kabina Kapitańska (Under Quarterdeck, x in [-7.5, 3.6], z in [13.4, 18.0])
    m.add_wall_z_openings(
        13.30,
        13.50,
        3.6,
        5.95,
        -7.5,
        3.6,
        &[
            (-4.00, -2.20, 4.50, 5.42), // Port cabin shootable window
            (-1.60, 0.40, 3.6, 5.50),   // Central open double doorway
            (1.00, 2.90, 4.50, 5.42),   // Starboard cabin shootable window
        ],
    );
    m.add_wall_x_openings(
        3.50,
        3.70,
        3.6,
        5.95,
        13.30,
        18.0,
        &[(15.00, 16.80, 3.6, 5.45)], // Side doorway from starboard aft stairs
    );
    m.add_box([-1.70, 3.64, 13.50], [-1.60, 5.44, 14.34]); // Swung-open double door leaf (port)
    m.add_box([0.40, 3.64, 13.50], [0.50, 5.44, 14.34]); // Swung-open double door leaf (starboard)
    m.add_box([-2.6, 3.6, 15.2], [0.4, 4.46, 16.6]); // Mahogany chart & war table
    m.add_box([-7.3, 3.6, 15.4], [-5.0, 4.35, 17.7]); // Captain's canopy berth
    m.add_box([-7.3, 3.6, 13.7], [-5.8, 5.55, 14.9]); // Bookcase & sea chest

    // Deck 2 cover: capstan + rum barrel clusters
    m.add_box([-0.65, 3.6, -6.65], [0.65, 4.8, -5.35]);
    for &(cx, cz) in &[(-3.2_f32, 1.0_f32), (3.2, -0.5), (-3.5, -5.8), (3.5, 5.5)] {
        m.add_box([cx - 0.75, 3.6, cz - 0.75], [cx + 0.75, 4.85, cz + 0.75]);
    }

    // =========================================================================
    // Deck 3: Forecastle (-Z) & Quarterdeck (+Z) (y = 6.2, slab y = 5.95..6.20)
    // =========================================================================
    m.add_box([-7.5, 5.95, -18.0], [7.5, 6.20, -13.0]); // Forecastle
    m.add_box([-7.5, 5.95, 12.5], [7.5, 6.20, 18.0]); // Quarterdeck

    // Deck 2 -> Deck 3 staircases (smooth ~27.5 deg walkable ramps)
    m.add_ramp_z(4.4, 7.0, -8.0, 3.6, -13.0, 6.2); // Starboard bow -> Forecastle
    m.add_ramp_z(-7.0, -4.4, 7.5, 3.6, 12.5, 6.2); // Port stern -> Quarterdeck

    // Deck 3 outer rails (full 2.2m anti-overboard collision height)
    m.add_box([-8.1, 6.2, -18.6], [-7.5, 8.4, -12.8]);
    m.add_box([7.5, 6.2, -18.6], [8.1, 8.4, -12.8]);
    m.add_box([-7.5, 6.2, -18.6], [7.5, 8.4, -18.0]);

    m.add_box([-8.1, 6.2, 12.3], [-7.5, 8.4, 18.6]);
    m.add_box([7.5, 6.2, 12.3], [8.1, 8.4, 18.6]);
    m.add_box([-7.5, 6.2, 18.0], [7.5, 8.4, 18.6]);

    // Low cover parapets overlooking Main Deck (chest-high, jumpable for drop attacks)
    m.add_box([-7.5, 6.2, -13.3], [4.2, 7.2, -12.95]);
    m.add_box([-4.2, 6.2, 12.45], [7.5, 7.2, 12.8]);

    // Forecastle galley chimney stack & Quarterdeck grand helm assembly
    m.add_box([5.65, 6.2, -16.95], [6.15, 7.75, -16.45]);
    m.add_box([-0.85, 6.2, 14.5], [0.85, 7.85, 16.0]);

    let spawns = vec![
        // Team 1 (Corsairs — Bow / Fore across all 4 decks)
        SpawnPoint {
            position: [-4.5, 6.25, -16.0],
            team: 1,
        },
        SpawnPoint {
            position: [4.5, 6.25, -16.0],
            team: 1,
        },
        SpawnPoint {
            position: [2.8, 3.65, -11.5],
            team: 1,
        },
        SpawnPoint {
            position: [-2.5, 0.05, -14.5],
            team: 1,
        },
        SpawnPoint {
            position: [3.2, -3.15, -15.5],
            team: 1,
        },
        // Team 2 (Buccaneers — Stern / Aft across all 4 decks)
        SpawnPoint {
            position: [-4.5, 6.25, 16.0],
            team: 2,
        },
        SpawnPoint {
            position: [4.5, 6.25, 16.0],
            team: 2,
        },
        SpawnPoint {
            position: [-2.8, 3.65, 11.0],
            team: 2,
        },
        SpawnPoint {
            position: [2.5, 0.05, 14.5],
            team: 2,
        },
        SpawnPoint {
            position: [-3.2, -3.15, 15.5],
            team: 2,
        },
    ];

    // Exterior ocean kill triggers surround the watertight oak hull at y = -1.2,
    // plus an under-keel trigger below the Orlop Hold (y = -4.5).
    let triggers = vec![
        TriggerVolume {
            name: "overboard_sea_port".to_owned(),
            kind: "kill".to_owned(),
            min: [-40.0, -12.0, -40.0],
            max: [-8.2, -1.2, 40.0],
        },
        TriggerVolume {
            name: "overboard_sea_starboard".to_owned(),
            kind: "kill".to_owned(),
            min: [8.2, -12.0, -40.0],
            max: [40.0, -1.2, 40.0],
        },
        TriggerVolume {
            name: "overboard_sea_bow".to_owned(),
            kind: "kill".to_owned(),
            min: [-8.2, -12.0, -40.0],
            max: [8.2, -1.2, -18.7],
        },
        TriggerVolume {
            name: "overboard_sea_stern".to_owned(),
            kind: "kill".to_owned(),
            min: [-8.2, -12.0, 18.7],
            max: [8.2, -1.2, 40.0],
        },
        TriggerVolume {
            name: "overboard_under_keel".to_owned(),
            kind: "kill".to_owned(),
            min: [-40.0, -12.0, -40.0],
            max: [40.0, -4.5, 40.0],
        },
    ];

    PgMap {
        name: "blacktide".to_owned(),
        half_extent: 32.0,
        vertices: m.vertices,
        indices: m.indices,
        spawns,
        triggers,
    }
}

fn main() {
    let map = build_blacktide_map();
    let bytes = map
        .encode()
        .expect("blacktide map must validate and encode");
    let manifest_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let out = manifest_dir.join("maps/blacktide.pgmap");
    if let Some(parent) = out.parent() {
        std::fs::create_dir_all(parent).expect("create maps directory");
    }
    std::fs::write(&out, &bytes).expect("write blacktide.pgmap");
    let godot_maps_dir = manifest_dir.join("../../godot/addons/popgun/games/fps/maps");
    if godot_maps_dir.is_dir() {
        let godot_out = godot_maps_dir.join("blacktide.pgmap");
        std::fs::write(&godot_out, &bytes).expect("write godot blacktide.pgmap");
    }
    println!(
        "wrote {} ({} bytes, {} vertices, {} triangles, {} spawns, {} triggers)",
        out.display(),
        bytes.len(),
        map.vertices.len(),
        map.indices.len(),
        map.spawns.len(),
        map.triggers.len(),
    );
}
