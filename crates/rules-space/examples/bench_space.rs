//! Reproducible space-MMO simulation & replication benchmark (`Open-Makers/game-server-engines#14`).
//!
//! Measures single-bubble wall-clock tick latency (p50/p95/p99/max), entity & combat event
//! throughput, and serialized per-entity replication bytes across declared player/NPC scales.

use std::collections::BTreeMap;
use std::time::Instant;

use hdrhistogram::Histogram;
use rules_space::{
    BTN_BOOST, BTN_FIRE_BALLISTIC, BTN_FIRE_LASER, BTN_FIRE_MISSILE, Obstacle, SafeZone,
    SpaceConfig, SpaceInput, SpaceRules,
};
use sim::{FieldWriter, JoinData, MapData, PlayerId, Sim};

struct Scenario {
    name: &'static str,
    players: usize,
    npc_patrols: u32,
    npc_pirates: u32,
    tick_hz: u32,
    ticks: u32,
}

fn run_scenario(sc: &Scenario) {
    let cfg = SpaceConfig {
        npc_patrols: sc.npc_patrols,
        npc_pirates: sc.npc_pirates,
        safe_zones: vec![SafeZone {
            center: [0.0, 0.0, 0.0],
            radius: 150.0,
        }],
        obstacles: (0..12)
            .map(|i| Obstacle {
                center: [
                    ((i as f32) * 1.1).cos() * 450.0,
                    ((i as f32) * 0.7).sin() * 120.0,
                    ((i as f32) * 1.1).sin() * 450.0,
                ],
                radius: 25.0,
                is_station: i == 0,
            })
            .collect(),
        ..SpaceConfig::default()
    };

    let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 0x504F_5047, sc.tick_hz);
    let players: Vec<PlayerId> = (1..=sc.players as u32).map(PlayerId).collect();
    for &p in &players {
        sim.join(p, &JoinData::default());
    }

    let mut hist = Histogram::<u64>::new_with_bounds(1, 60_000_000, 3).expect("histogram");
    let mut total_events: u64 = 0;
    let mut total_rep_bytes: u64 = 0;

    // Warmup 20 ticks before measuring.
    for tick in 0..(sc.ticks + 20) {
        let mut inputs = BTreeMap::new();
        for (idx, &p) in players.iter().enumerate() {
            let phase = (tick as usize + idx) % 16;
            let buttons = match phase {
                0 | 4 => BTN_FIRE_LASER | BTN_BOOST,
                2 => BTN_FIRE_BALLISTIC,
                8 => BTN_FIRE_MISSILE,
                _ => 0,
            };
            inputs.insert(
                p,
                SpaceInput {
                    thrust_x: if phase < 8 { 100 } else { -80 },
                    thrust_y: if idx % 2 == 0 { 40 } else { -40 },
                    thrust_z: 120,
                    pitch: 20,
                    yaw: 35,
                    roll: 10,
                    buttons,
                    client_tick: tick.saturating_sub(2),
                    ..SpaceInput::default()
                },
            );
        }

        let start = Instant::now();
        let events = sim.tick(inputs);
        let elapsed_us = start.elapsed().as_micros().max(1) as u64;

        if tick >= 20 {
            let _ = hist.record(elapsed_us);
            total_events += events.len() as u64;
            if tick == sc.ticks + 19 {
                let mut writer = FieldWriter::default();
                for (id, _) in sim.world.iter() {
                    sim.write_entity(id, &mut writer);
                }
                total_rep_bytes = writer.as_bytes().len() as u64;
            }
        }
    }

    let budget_us = 1_000_000 / u64::from(sc.tick_hz);
    let entities = sim.world.iter().count();
    let bytes_per_entity = total_rep_bytes as f64 / entities.max(1) as f64;
    let p50 = hist.value_at_quantile(0.50);
    let p95 = hist.value_at_quantile(0.95);
    let p99 = hist.value_at_quantile(0.99);
    let max = hist.max();
    let cpu_pct = (p95 as f64 / budget_us as f64) * 100.0;

    println!(
        "{:<18} | players={:<4} npcs={:<3} entities={:<4} | hz={:<2} budget={}us | p50={:<5}us p95={:<5}us p99={:<5}us max={:<6}us | cpu_p95={:>5.1}% | events/s={:<6} | rep={:.1}B/ent",
        sc.name,
        sc.players,
        sc.npc_patrols + sc.npc_pirates,
        entities,
        sc.tick_hz,
        budget_us,
        p50,
        p95,
        p99,
        max,
        cpu_pct,
        (total_events * u64::from(sc.tick_hz)) / u64::from(sc.ticks),
        bytes_per_entity,
    );
}

fn main() {
    let scenarios = [
        Scenario {
            name: "small-sector",
            players: 100,
            npc_patrols: 10,
            npc_pirates: 10,
            tick_hz: 20,
            ticks: 200,
        },
        Scenario {
            name: "medium-battle",
            players: 500,
            npc_patrols: 25,
            npc_pirates: 25,
            tick_hz: 20,
            ticks: 200,
        },
        Scenario {
            name: "large-fleet",
            players: 1000,
            npc_patrols: 50,
            npc_pirates: 50,
            tick_hz: 20,
            ticks: 100,
        },
    ];

    println!("=== rules-space single-bubble benchmark (release) ===");
    for sc in &scenarios {
        run_scenario(sc);
    }
}
