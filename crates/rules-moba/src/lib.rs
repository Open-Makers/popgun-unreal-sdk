//! Deterministic MOBA ruleset (`Open-Makers/game-server-engines#28`).
//!
//! Features:
//! - 20–30 Hz command-driven simulation (`MoveTo`, `AttackTarget`, `CastAbility`, `BuyItem`).
//! - Navmesh waypoint-graph pathfinding (deterministic Dijkstra/A*) + steering unit avoidance.
//! - Schema-configured abilities (cooldowns, cast times, range, AoE radius, damage/heal,
//!   `Stun` / `Slow` status effects), lanes, towers, periodic minion waves, gold, XP/levels,
//!   and shop items.
//! - Server-authoritative Fog of War (`visible_entities_for_team` & `build_team_snapshot`):
//!   enemies outside allied vision are never emitted to opposing team clients.
//! - Deterministic minion/tower AI and command-log replay; zero server-only dependencies.

pub mod map;
pub use map::{MobaMap, TeamPair, TowerSpawn};

/// Panel metadata and default values for `[game]` in `server.toml`.
pub const SETTINGS_TOML: &str = include_str!("../settings.toml");

use std::collections::{BTreeMap, BinaryHeap};
use std::sync::Arc;

use glam::{Quat, Vec2, Vec3};
use serde::{Deserialize, Serialize};
use sim::{
    Entity, EntityId, FieldWriter, GameRules, JoinData, MapData, PlayerId, Replication, Schema,
    StepCtx, Wire, World,
};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, bitcode::Encode, bitcode::Decode)]
pub enum MobaCommand {
    #[default]
    Idle,
    /// Click-to-move destination in decimeters (fixed-point integer for deterministic wire format).
    MoveTo { x_dm: i32, z_dm: i32 },
    /// Cast schema ability `slot` (0..3) at target coordinates in decimeters.
    CastAbility { slot: u8, x_dm: i32, z_dm: i32 },
    /// Purchase shop item by index.
    BuyItem { item_id: u16 },
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, bitcode::Encode, bitcode::Decode)]
pub struct MobaInput {
    pub cmd_seq: u16,
    pub command: MobaCommand,
}

impl Wire for MobaInput {}

pub const STATUS_STUNNED: u8 = 1 << 0;
pub const STATUS_SLOWED: u8 = 1 << 1;
pub const STATUS_CASTING: u8 = 1 << 2;
pub const STATUS_TOWER_AGGRO: u8 = 1 << 3;
pub const STATUS_DEAD: u8 = 1 << 4;

pub const MAX_INVENTORY_SLOTS: usize = 6;

const FOUNTAIN_HEAL_RADIUS: f32 = 8.0;
const FOUNTAIN_HP_REGEN_PER_SEC: f32 = 120.0;
const FOUNTAIN_MANA_REGEN_PER_SEC: f32 = 80.0;

#[derive(Clone, Debug, Default, PartialEq, bitcode::Encode, bitcode::Decode)]
pub struct MobaHudSnapshot {
    pub gold: u32,
    pub xp: u32,
    pub team1_kills: u32,
    pub team2_kills: u32,
    pub wave_number: u32,
    pub max_hp: f32,
    pub max_mana: f32,
    pub wave_timer_secs: f32,
    pub respawn_timer_secs: f32,
    pub rematch_timer_secs: f32,
    pub cooldown_remaining: [f32; 4],
    pub items: [u16; MAX_INVENTORY_SLOTS],
    pub match_epoch: u16,
    pub attack_damage: u16,
    pub move_speed_dm: u16,
    pub local_team: u8,
    pub winner_team: u8,
    pub level: u8,
    pub status_flags: u8,
    pub team1_core_hp_pct: u8,
    pub team2_core_hp_pct: u8,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum MobaEvent {
    AbilityCast {
        caster: PlayerId,
        slot: u8,
        target: Vec2,
    },
    UnitKilled {
        killer_team: u8,
        victim: EntityId,
        gold_awarded: u32,
    },
    ItemBought {
        player: PlayerId,
        item_id: u16,
    },
    WaveSpawned {
        wave_index: u32,
    },
}

impl Wire for MobaEvent {}

impl std::fmt::Display for MobaEvent {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
pub enum AbilityStatus {
    None,
    Stun { duration: f32 },
    Slow { duration: f32, factor: f32 },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum AbilityEffect {
    Damage,
    Blink,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AbilitySpec {
    pub name: String,
    pub cooldown_secs: f32,
    pub cast_time_secs: f32,
    pub range: f32,
    pub aoe_radius: f32,
    pub damage: f32,
    pub mana_cost: f32,
    pub status: AbilityStatus,
    pub effect: AbilityEffect,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ItemSpec {
    pub id: u16,
    pub name: String,
    pub cost: u32,
    pub bonus_hp: f32,
    pub bonus_damage: f32,
    pub bonus_speed: f32,
    pub bonus_mana: f32,
    pub cdr_pct: f32,
}

/// Waypoint navigation graph exported from Godot NavigationMesh / lane layout.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct NavGraph {
    pub nodes: Vec<[f32; 2]>,
    pub edges: Vec<(usize, usize)>,
}

impl NavGraph {
    fn nearest_node(&self, p: Vec2) -> Option<usize> {
        self.nodes
            .iter()
            .enumerate()
            .min_by(|(_, a), (_, b)| {
                let da = Vec2::from_array(**a).distance_squared(p);
                let db = Vec2::from_array(**b).distance_squared(p);
                da.total_cmp(&db)
            })
            .map(|(i, _)| i)
    }

    /// Deterministic Dijkstra path from `from` to `to` over the waypoint graph.
    pub fn find_path(&self, from: Vec2, to: Vec2) -> Vec<Vec2> {
        let (Some(start), Some(goal)) = (self.nearest_node(from), self.nearest_node(to)) else {
            return vec![to];
        };
        if start == goal || from.distance(to) < 12.0 {
            return vec![to];
        }

        let n = self.nodes.len();
        let mut adj: Vec<Vec<(usize, u32)>> = vec![Vec::new(); n];
        for &(a, b) in &self.edges {
            if a < n && b < n {
                let d = (Vec2::from_array(self.nodes[a]).distance(Vec2::from_array(self.nodes[b]))
                    * 100.0) as u32;
                adj[a].push((b, d));
                adj[b].push((a, d));
            }
        }

        let mut dist = vec![u32::MAX; n];
        let mut prev: Vec<Option<usize>> = vec![None; n];
        let mut heap: BinaryHeap<(std::cmp::Reverse<u32>, std::cmp::Reverse<usize>)> =
            BinaryHeap::new();
        dist[start] = 0;
        heap.push((std::cmp::Reverse(0), std::cmp::Reverse(start)));

        while let Some((std::cmp::Reverse(d), std::cmp::Reverse(u))) = heap.pop() {
            if d > dist[u] {
                continue;
            }
            if u == goal {
                break;
            }
            for &(v, w) in &adj[u] {
                let nd = d.saturating_add(w);
                if nd < dist[v] {
                    dist[v] = nd;
                    prev[v] = Some(u);
                    heap.push((std::cmp::Reverse(nd), std::cmp::Reverse(v)));
                }
            }
        }

        let mut path = Vec::new();
        let mut cur = Some(goal);
        while let Some(node) = cur {
            path.push(Vec2::from_array(self.nodes[node]));
            cur = prev[node];
        }
        path.reverse();
        if path.len() >= 2 {
            let last_idx = path.len() - 1;
            let prev_end = path[last_idx - 1];
            let goal_node = path[last_idx];
            if goal_node.distance(to) < 8.0 && prev_end.distance(to) < prev_end.distance(goal_node)
            {
                path[last_idx] = to;
            } else if goal_node.distance(to) >= 1.0 {
                path.push(to);
            } else {
                path[last_idx] = to;
            }
        } else if path.last().is_some_and(|p| p.distance(to) >= 1.0) {
            path.push(to);
        } else if let Some(last) = path.last_mut() {
            *last = to;
        }

        if path.len() >= 2 {
            let first = path[0];
            let next = path[1];
            let seg = next - first;
            let seg_len_sq = seg.length_squared();
            let passed_start = if seg_len_sq > 1e-4 {
                let t = (from - first).dot(seg) / seg_len_sq;
                let closest = first + seg * t.clamp(0.0, 1.0);
                t > 0.0 && from.distance(closest) <= 12.0
            } else {
                true
            };
            if first.distance(from) < 4.0 || passed_start {
                path.remove(0);
            }
        }
        path
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MobaConfig {
    pub hero_base_hp: f32,
    pub hero_base_mana: f32,
    pub hero_mana_regen: f32,
    pub hero_base_speed: f32,
    pub hero_base_damage: f32,
    pub starting_gold: u32,
    pub hero_attack_range: f32,
    pub hero_attack_cooldown: f32,
    pub hero_vision_radius: f32,
    pub minion_hp: f32,
    pub minion_damage: f32,
    pub minion_speed: f32,
    pub minion_vision_radius: f32,
    pub minion_gold_bounty: u32,
    pub minion_xp_bounty: u32,
    pub hero_gold_bounty: u32,
    pub hero_xp_bounty: u32,
    pub wave_interval_secs: f32,
    pub minions_per_lane: u8,
    pub tower_hp: f32,
    pub tower_damage: f32,
    pub tower_range: f32,
    pub tower_cooldown: f32,
    pub tower_vision_radius: f32,
    pub core_hp: f32,
    pub rematch_delay_secs: f32,
    pub avoidance_radius: f32,
    #[serde(skip, default = "builtin_abilities")]
    pub abilities: Vec<AbilitySpec>,
    #[serde(skip, default = "builtin_items")]
    pub items: Vec<ItemSpec>,
    #[serde(skip)]
    pub map: Option<Arc<MobaMap>>,
}

impl Schema for MobaConfig {}

pub const MAX_STARTING_GOLD: u32 = 1_000_000;
pub const MAX_BOUNTY: u32 = 100_000;
pub const MAX_NAV_EDGES: usize = 16_384;

impl MobaConfig {
    /// Returns the MOBA config built from `SETTINGS_TOML` with the `maps/three-lane.toml` fixture loaded.
    #[cfg(any(test, feature = "test-support"))]
    #[must_use]
    pub fn test_fixture() -> Self {
        let settings =
            config::settings::parse(SETTINGS_TOML).expect("valid rules-moba settings.toml");
        let table = config::settings::defaults_table(&settings);
        let mut cfg: Self = toml::Value::Table(table)
            .try_into()
            .expect("rules-moba settings.toml defaults deserialize into MobaConfig");
        cfg.map = Some(Arc::new(MobaMap::test_fixture()));
        cfg.validate()
            .expect("rules-moba test_fixture must pass validate()");
        cfg
    }

    pub fn validate(&self) -> Result<(), String> {
        let map = self
            .map
            .as_deref()
            .ok_or_else(|| "map: missing".to_owned())?;
        map.validate()?;
        check_positive("hero_base_hp", self.hero_base_hp)?;
        check_non_negative("hero_base_mana", self.hero_base_mana)?;
        check_non_negative("hero_mana_regen", self.hero_mana_regen)?;
        check_positive("hero_base_speed", self.hero_base_speed)?;
        check_positive("hero_base_damage", self.hero_base_damage)?;
        check_max_u32("starting_gold", self.starting_gold, MAX_STARTING_GOLD)?;
        check_positive("hero_attack_range", self.hero_attack_range)?;
        check_positive("hero_attack_cooldown", self.hero_attack_cooldown)?;
        check_positive("hero_vision_radius", self.hero_vision_radius)?;
        check_positive("minion_hp", self.minion_hp)?;
        check_positive("minion_damage", self.minion_damage)?;
        check_positive("minion_speed", self.minion_speed)?;
        check_positive("minion_vision_radius", self.minion_vision_radius)?;
        check_max_u32("minion_gold_bounty", self.minion_gold_bounty, MAX_BOUNTY)?;
        check_max_u32("minion_xp_bounty", self.minion_xp_bounty, MAX_BOUNTY)?;
        check_max_u32("hero_gold_bounty", self.hero_gold_bounty, MAX_BOUNTY)?;
        check_max_u32("hero_xp_bounty", self.hero_xp_bounty, MAX_BOUNTY)?;
        check_positive("wave_interval_secs", self.wave_interval_secs)?;
        if self.minions_per_lane > 16 {
            return Err(format!(
                "minions_per_lane must be <= 16 (got {})",
                self.minions_per_lane
            ));
        }
        check_positive("tower_hp", self.tower_hp)?;
        check_positive("tower_damage", self.tower_damage)?;
        check_positive("tower_range", self.tower_range)?;
        check_positive("tower_cooldown", self.tower_cooldown)?;
        check_positive("tower_vision_radius", self.tower_vision_radius)?;
        check_positive("core_hp", self.core_hp)?;
        check_non_negative("rematch_delay_secs", self.rematch_delay_secs)?;
        check_positive("avoidance_radius", self.avoidance_radius)?;

        if self.abilities.len() > 4 {
            return Err(format!(
                "abilities: at most 4 entries (got {})",
                self.abilities.len()
            ));
        }
        for (i, ab) in self.abilities.iter().enumerate() {
            check_positive(&format!("abilities[{i}].cooldown_secs"), ab.cooldown_secs)?;
            check_non_negative(&format!("abilities[{i}].cast_time_secs"), ab.cast_time_secs)?;
            check_positive(&format!("abilities[{i}].range"), ab.range)?;
            check_non_negative(&format!("abilities[{i}].aoe_radius"), ab.aoe_radius)?;
            check_non_negative(&format!("abilities[{i}].damage"), ab.damage)?;
            check_non_negative(&format!("abilities[{i}].mana_cost"), ab.mana_cost)?;
            match ab.status {
                AbilityStatus::None => {}
                AbilityStatus::Stun { duration } => {
                    check_positive(&format!("abilities[{i}].status.duration"), duration)?;
                }
                AbilityStatus::Slow { duration, factor } => {
                    check_positive(&format!("abilities[{i}].status.duration"), duration)?;
                    if !factor.is_finite() || factor <= 0.0 || factor > 1.0 {
                        return Err(format!(
                            "abilities[{i}].status.factor must be in (0, 1] (got {factor})"
                        ));
                    }
                }
            }
        }

        if self.items.len() > 64 {
            return Err(format!(
                "items: at most 64 entries (got {})",
                self.items.len()
            ));
        }
        let mut seen_ids = std::collections::BTreeSet::new();
        for (i, item) in self.items.iter().enumerate() {
            if item.id == 0 {
                return Err(format!("items[{i}].id must be > 0"));
            }
            if !seen_ids.insert(item.id) {
                return Err(format!("items[{i}].id duplicate id {}", item.id));
            }
            check_non_negative(&format!("items[{i}].bonus_hp"), item.bonus_hp)?;
            check_non_negative(&format!("items[{i}].bonus_damage"), item.bonus_damage)?;
            check_non_negative(&format!("items[{i}].bonus_speed"), item.bonus_speed)?;
            check_non_negative(&format!("items[{i}].bonus_mana"), item.bonus_mana)?;
            if !item.cdr_pct.is_finite() || !(0.0..=1.0).contains(&item.cdr_pct) {
                return Err(format!(
                    "items[{i}].cdr_pct must be in 0..=1 (got {})",
                    item.cdr_pct
                ));
            }
        }
        Ok(())
    }
}

fn check_max_u32(name: &str, v: u32, max: u32) -> Result<(), String> {
    if v <= max {
        Ok(())
    } else {
        Err(format!("{name} must be <= {max} (got {v})"))
    }
}

fn check_positive(name: &str, v: f32) -> Result<(), String> {
    if v.is_finite() && v > 0.0 {
        Ok(())
    } else {
        Err(format!("{name} must be finite and > 0 (got {v})"))
    }
}

fn check_non_negative(name: &str, v: f32) -> Result<(), String> {
    if v.is_finite() && v >= 0.0 {
        Ok(())
    } else {
        Err(format!("{name} must be finite and >= 0 (got {v})"))
    }
}

fn builtin_abilities() -> Vec<AbilitySpec> {
    vec![
        AbilitySpec {
            name: "Arcane Bolt".into(),
            cooldown_secs: 4.0,
            cast_time_secs: 0.15,
            range: 14.0,
            aoe_radius: 3.5,
            damage: 110.0,
            mana_cost: 45.0,
            status: AbilityStatus::Slow {
                duration: 2.0,
                factor: 0.6,
            },
            effect: AbilityEffect::Damage,
        },
        AbilitySpec {
            name: "Shockwave".into(),
            cooldown_secs: 10.0,
            cast_time_secs: 0.25,
            range: 10.0,
            aoe_radius: 5.0,
            damage: 140.0,
            mana_cost: 80.0,
            status: AbilityStatus::Stun { duration: 1.2 },
            effect: AbilityEffect::Damage,
        },
        AbilitySpec {
            name: "Phase Step".into(),
            cooldown_secs: 12.0,
            cast_time_secs: 0.05,
            range: 9.0,
            aoe_radius: 0.0,
            damage: 0.0,
            mana_cost: 60.0,
            status: AbilityStatus::None,
            effect: AbilityEffect::Blink,
        },
        AbilitySpec {
            name: "Astral Meteor".into(),
            cooldown_secs: 35.0,
            cast_time_secs: 0.45,
            range: 16.0,
            aoe_radius: 6.5,
            damage: 280.0,
            mana_cost: 120.0,
            status: AbilityStatus::Stun { duration: 1.5 },
            effect: AbilityEffect::Damage,
        },
    ]
}

fn builtin_items() -> Vec<ItemSpec> {
    vec![
        ItemSpec {
            id: 1,
            name: "Iron Blade".into(),
            cost: 350,
            bonus_hp: 0.0,
            bonus_damage: 20.0,
            bonus_speed: 0.0,
            bonus_mana: 0.0,
            cdr_pct: 0.0,
        },
        ItemSpec {
            id: 2,
            name: "Swift Boots".into(),
            cost: 300,
            bonus_hp: 50.0,
            bonus_damage: 0.0,
            bonus_speed: 1.2,
            bonus_mana: 0.0,
            cdr_pct: 0.0,
        },
        ItemSpec {
            id: 3,
            name: "Sapphire Tome".into(),
            cost: 400,
            bonus_hp: 0.0,
            bonus_damage: 0.0,
            bonus_speed: 0.0,
            bonus_mana: 150.0,
            cdr_pct: 0.15,
        },
        ItemSpec {
            id: 4,
            name: "Aegis Bulwark".into(),
            cost: 450,
            bonus_hp: 220.0,
            bonus_damage: 10.0,
            bonus_speed: 0.0,
            bonus_mana: 0.0,
            cdr_pct: 0.0,
        },
    ]
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UnitKind {
    Hero = 0,
    Minion = 1,
    Tower = 2,
    Core = 3,
}

impl UnitKind {
    pub fn radius(self) -> f32 {
        match self {
            Self::Hero => 0.6,
            Self::Minion => 0.5,
            Self::Tower => 1.5,
            Self::Core => 2.2,
        }
    }
}

#[derive(Clone, Debug)]
pub struct PendingCast {
    pub slot: u8,
    pub target: Vec2,
    pub remaining_secs: f32,
}

#[derive(Clone, Debug)]
pub struct MobaUnit {
    pub kind: UnitKind,
    pub team: u8,
    pub player: Option<PlayerId>,
    pub lane: u8,
    pub radius: f32,
    pub hp: f32,
    pub max_hp: f32,
    pub mana: f32,
    pub max_mana: f32,
    pub move_speed: f32,
    pub attack_damage: f32,
    pub attack_range: f32,
    pub attack_cooldown: f32,
    pub vision_radius: f32,
    pub level: u8,
    pub xp: u32,
    pub gold: u32,
    pub alive: bool,
    pub respawn_timer: f32,
    pub stun_timer: f32,
    pub slow_timer: f32,
    pub slow_factor: f32,
    pub yaw: f32,
    pub cast_seq: u8,
    pub tower_aggro: bool,
    pub ability_cooldowns: [f32; 4],
    pub pending_cast: Option<PendingCast>,
    pub waypoints: Vec<Vec2>,
    pub items: Vec<u16>,
}

impl MobaUnit {
    pub fn status_flags(&self) -> u8 {
        if !self.alive {
            return STATUS_DEAD;
        }
        let mut flags = 0_u8;
        if self.stun_timer > 0.0 {
            flags |= STATUS_STUNNED;
        }
        if self.slow_timer > 0.0 {
            flags |= STATUS_SLOWED;
        }
        if self.pending_cast.is_some() {
            flags |= STATUS_CASTING;
        }
        if self.tower_aggro {
            flags |= STATUS_TOWER_AGGRO;
        }
        flags
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct HudDiscreteSig {
    gold: u32,
    xp: u32,
    team1_kills: u32,
    team2_kills: u32,
    wave_number: u32,
    items: [u16; MAX_INVENTORY_SLOTS],
    match_epoch: u16,
    attack_damage: u16,
    move_speed_dm: u16,
    local_team: u8,
    winner_team: u8,
    level: u8,
    status_flags: u8,
    team1_core_hp_pct: u8,
    team2_core_hp_pct: u8,
    cooldown_ready_mask: u8,
}

pub struct MobaState {
    pub map: Option<Arc<MobaMap>>,
    pub players: BTreeMap<PlayerId, EntityId>,
    pub units: BTreeMap<EntityId, MobaUnit>,
    pub last_cmd_seq: BTreeMap<PlayerId, u16>,
    pending_hud: BTreeMap<PlayerId, Vec<u8>>,
    last_hud_sig: BTreeMap<PlayerId, HudDiscreteSig>,
    pub wave_timer: f32,
    pub wave_count: u32,
    pub team_kills: [u32; 3],
    pub winner_team: u8,
    pub rematch_timer: f32,
    pub match_epoch: u16,
    hero_base_hp: f32,
    hero_base_mana: f32,
    hero_base_speed: f32,
    hero_base_damage: f32,
    hero_attack_range: f32,
    hero_vision_radius: f32,
    starting_gold: u32,
}

impl MobaState {
    /// Server-authoritative Fog of War interest filter:
    /// returns ONLY allied entities plus enemy entities currently inside allied vision radius.
    /// Hidden enemy entities are never included and must never be serialized to that team's clients.
    pub fn visible_entities_for_team(&self, world: &World, team: u8) -> Vec<EntityId> {
        let observers: Vec<(Vec2, f32)> = self
            .units
            .iter()
            .filter_map(|(&id, u)| {
                if u.team == team && u.alive {
                    let p = world.get(id)?.position;
                    Some((Vec2::new(p.x, p.z), u.vision_radius))
                } else {
                    None
                }
            })
            .collect();

        let mut visible = Vec::new();
        for (&id, u) in &self.units {
            if !u.alive {
                continue;
            }
            if u.team == team {
                visible.push(id);
                continue;
            }
            let Some(ent) = world.get(id) else {
                continue;
            };
            let pos = Vec2::new(ent.position.x, ent.position.z);
            if observers
                .iter()
                .any(|(obs, r)| obs.distance_squared(pos) <= r * r)
            {
                visible.push(id);
            }
        }
        visible
    }

    /// Serializes a fog-of-war filtered snapshot for `team` so opposing hidden units never leak.
    pub fn build_team_snapshot(&self, world: &World, team: u8) -> Vec<(EntityId, Vec<u8>)> {
        self.visible_entities_for_team(world, team)
            .into_iter()
            .map(|id| {
                let mut w = FieldWriter::default();
                MobaRules::write_entity(self, world, id, &mut w);
                (id, w.as_bytes().to_vec())
            })
            .collect()
    }
}

pub struct MobaRules;

pub const RULES_VERSION: u16 = 4;

impl GameRules for MobaRules {
    const VERSION: u16 = RULES_VERSION;

    type Input = MobaInput;
    type Event = MobaEvent;
    type Config = MobaConfig;
    type State = MobaState;

    fn init(_map: &MapData, cfg: &Self::Config, world: &mut World) -> Self::State {
        let mut st = MobaState {
            map: cfg.map.clone(),
            players: BTreeMap::new(),
            units: BTreeMap::new(),
            last_cmd_seq: BTreeMap::new(),
            pending_hud: BTreeMap::new(),
            last_hud_sig: BTreeMap::new(),
            wave_timer: 0.0,
            wave_count: 0,
            team_kills: [0; 3],
            winner_team: 0,
            rematch_timer: 0.0,
            match_epoch: 1,
            hero_base_hp: cfg.hero_base_hp,
            hero_base_mana: cfg.hero_base_mana,
            hero_base_speed: cfg.hero_base_speed,
            hero_base_damage: cfg.hero_base_damage,
            hero_attack_range: cfg.hero_attack_range,
            hero_vision_radius: cfg.hero_vision_radius,
            starting_gold: cfg.starting_gold,
        };
        if let Some(map) = cfg.map.as_deref() {
            spawn_structures(&mut st, world, cfg, map);
        }
        st
    }

    fn sanitize(input: &mut Self::Input, cfg: &Self::Config) {
        let Some(map) = cfg.map.as_deref() else {
            return;
        };
        let lim = (map.half_extent * 10.0) as i32;
        match &mut input.command {
            MobaCommand::MoveTo { x_dm, z_dm } => {
                *x_dm = (*x_dm).clamp(-lim, lim);
                *z_dm = (*z_dm).clamp(-lim, lim);
            }
            MobaCommand::CastAbility { slot, x_dm, z_dm } => {
                *slot = (*slot).min(3);
                *x_dm = (*x_dm).clamp(-lim, lim);
                *z_dm = (*z_dm).clamp(-lim, lim);
            }
            MobaCommand::BuyItem { .. } | MobaCommand::Idle => {}
        }
    }

    fn on_join(st: &mut Self::State, world: &mut World, p: PlayerId, _data: &JoinData) {
        let Some(map) = st.map.as_deref() else {
            return;
        };
        let team = if p.0.is_multiple_of(2) { 2 } else { 1 };
        let base = map.base_pos(team);
        let offset = Vec2::new((p.0 as f32 % 5.0) * 1.8 - 3.6, 0.0);
        let spawn = base + offset;
        let id = world.spawn(Entity {
            position: Vec3::new(spawn.x, 0.0, spawn.y),
            rotation: Quat::IDENTITY,
            velocity: Vec3::ZERO,
            owner: Some(p),
            replication: Replication::REPLICATED,
        });
        st.players.insert(p, id);
        st.last_hud_sig.remove(&p);
        st.pending_hud.remove(&p);
        st.units.insert(
            id,
            MobaUnit {
                kind: UnitKind::Hero,
                team,
                player: Some(p),
                lane: 1,
                radius: UnitKind::Hero.radius(),
                hp: st.hero_base_hp,
                max_hp: st.hero_base_hp,
                mana: st.hero_base_mana,
                max_mana: st.hero_base_mana,
                move_speed: st.hero_base_speed,
                attack_damage: st.hero_base_damage,
                attack_range: st.hero_attack_range,
                attack_cooldown: 0.0,
                vision_radius: st.hero_vision_radius,
                level: 1,
                xp: 0,
                gold: st.starting_gold,
                alive: true,
                respawn_timer: 0.0,
                stun_timer: 0.0,
                slow_timer: 0.0,
                slow_factor: 0.6,
                yaw: initial_yaw(map, team),
                cast_seq: 0,
                tower_aggro: false,
                ability_cooldowns: [0.0; 4],
                pending_cast: None,
                waypoints: Vec::new(),
                items: Vec::new(),
            },
        );
    }

    fn on_leave(st: &mut Self::State, world: &mut World, p: PlayerId) {
        st.last_cmd_seq.remove(&p);
        st.last_hud_sig.remove(&p);
        st.pending_hud.remove(&p);
        if let Some(id) = st.players.remove(&p) {
            st.units.remove(&id);
            world.despawn(id);
        }
    }

    fn on_reconnect(st: &mut Self::State, p: PlayerId) {
        st.last_cmd_seq.remove(&p);
        st.last_hud_sig.remove(&p);
        st.pending_hud.remove(&p);
    }

    fn step(st: &mut Self::State, ctx: &mut StepCtx<'_, Self>, cfg: &Self::Config) {
        let Some(map) = cfg.map.as_deref() else {
            return;
        };
        let dt = ctx.dt;

        // Post-match victory freeze: consume sequenced commands so they cannot replay on rematch,
        // skip combat/waves/movement, count down rematch_timer, and emit HUD updates.
        if st.winner_team != 0 {
            let ordered_players: Vec<PlayerId> = st.players.keys().copied().collect();
            for player_id in ordered_players {
                if let Some(input) = ctx.inputs.get(&player_id) {
                    let _ = accept_command(&mut st.last_cmd_seq, player_id, input);
                }
            }
            st.rematch_timer = (st.rematch_timer - dt).max(0.0);
            if st.rematch_timer <= 0.0 && cfg.rematch_delay_secs > 0.0 {
                reset_match(st, ctx.world, cfg, map);
            }
            emit_hud_snapshots(st, ctx.tick);
            return;
        }

        // 1. Periodic deterministic minion waves across all 3 lanes.
        st.wave_timer -= dt;
        if st.wave_timer <= 0.0 {
            st.wave_timer = cfg.wave_interval_secs;
            st.wave_count += 1;
            spawn_minion_wave(st, ctx.world, cfg, map);
            ctx.emit(MobaEvent::WaveSpawned {
                wave_index: st.wave_count,
            });
        }

        // 2. Apply player commands in deterministic player order.
        let ordered_players: Vec<(PlayerId, EntityId)> =
            st.players.iter().map(|(&p, &e)| (p, e)).collect();
        for (player_id, ent_id) in ordered_players {
            let Some(input) = ctx.inputs.get(&player_id) else {
                continue;
            };
            if !accept_command(&mut st.last_cmd_seq, player_id, input) {
                continue;
            }
            let Some(pos3) = ctx.world.get(ent_id).map(|e| e.position) else {
                continue;
            };
            let pos = Vec2::new(pos3.x, pos3.z);
            let Some(unit) = st.units.get_mut(&ent_id) else {
                continue;
            };
            if !unit.alive {
                continue;
            }
            match input.command {
                MobaCommand::MoveTo { x_dm, z_dm } => {
                    let dest = Vec2::new(x_dm as f32 * 0.1, z_dm as f32 * 0.1);
                    unit.waypoints = map.nav.find_path(pos, dest);
                }
                MobaCommand::CastAbility { slot, x_dm, z_dm } => {
                    let idx = slot as usize;
                    if let Some(spec) = cfg.abilities.get(idx)
                        && unit.stun_timer <= 0.0
                        && unit.pending_cast.is_none()
                        && unit.ability_cooldowns[idx] <= 0.0
                        && unit.mana >= spec.mana_cost
                    {
                        let raw_target = Vec2::new(x_dm as f32 * 0.1, z_dm as f32 * 0.1);
                        let dist = pos.distance(raw_target);
                        // Allow 0.75m wire-quantization / RTT-movement slack on clamped max-range
                        // reticle casts while clamping the resolved impact back onto `spec.range`.
                        let in_range =
                            spec.effect == AbilityEffect::Blink || dist <= spec.range + 0.75;
                        if in_range {
                            let target = if dist > spec.range && dist > 1e-4 {
                                pos + (raw_target - pos) * (spec.range / dist)
                            } else {
                                raw_target
                            };
                            unit.mana -= spec.mana_cost;
                            let total_cdr: f32 = unit
                                .items
                                .iter()
                                .filter_map(|&item_id| cfg.items.iter().find(|it| it.id == item_id))
                                .map(|it| it.cdr_pct)
                                .sum::<f32>()
                                .clamp(0.0, 0.40);
                            unit.ability_cooldowns[idx] = spec.cooldown_secs * (1.0 - total_cdr);
                            let dir = target - pos;
                            if let Some(yaw) = yaw_from_dir(dir.x, dir.y) {
                                unit.yaw = yaw;
                            }
                            unit.pending_cast = Some(PendingCast {
                                slot,
                                target,
                                remaining_secs: spec.cast_time_secs,
                            });
                        }
                    }
                }
                MobaCommand::BuyItem { item_id } => {
                    if unit.items.len() < MAX_INVENTORY_SLOTS
                        && let Some(item) = cfg.items.iter().find(|i| i.id == item_id)
                        && unit.gold >= item.cost
                    {
                        unit.gold -= item.cost;
                        unit.max_hp += item.bonus_hp;
                        unit.hp += item.bonus_hp;
                        if item.bonus_mana > 0.0 {
                            unit.max_mana += item.bonus_mana;
                            unit.mana = (unit.mana + item.bonus_mana).min(unit.max_mana);
                        }
                        unit.attack_damage += item.bonus_damage;
                        unit.move_speed += item.bonus_speed;
                        unit.items.push(item_id);
                        ctx.emit(MobaEvent::ItemBought {
                            player: player_id,
                            item_id,
                        });
                    }
                }
                MobaCommand::Idle => {}
            }
        }

        // 3. Snapshot unit positions for deterministic avoidance, targeting, and AoE resolution.
        for u in st.units.values_mut() {
            u.tower_aggro = false;
        }
        let snapshot: Vec<(EntityId, UnitKind, u8, Vec2, f32, bool)> = st
            .units
            .iter()
            .filter_map(|(&id, u)| {
                let p = ctx.world.get(id)?.position;
                Some((id, u.kind, u.team, Vec2::new(p.x, p.z), u.radius, u.alive))
            })
            .collect();

        // 4. Timers, movement with waypoint following + steering avoidance, and pending casts.
        let mut completed_casts: Vec<(PlayerId, u8, u8, Vec2)> = Vec::new();
        let mut attacks: Vec<(EntityId, u8, EntityId, f32)> = Vec::new();
        let mut tower_targets: Vec<EntityId> = Vec::new();

        let unit_ids: Vec<EntityId> = st.units.keys().copied().collect();
        for id in unit_ids {
            let Some(pos3) = ctx.world.get(id).map(|e| e.position) else {
                continue;
            };
            let pos = Vec2::new(pos3.x, pos3.z);
            let Some(u) = st.units.get_mut(&id) else {
                continue;
            };

            if !u.alive {
                if u.kind == UnitKind::Hero {
                    u.respawn_timer -= dt;
                    if u.respawn_timer <= 0.0 {
                        let spawn = map.base_pos(u.team);
                        if let Some(ent) = ctx.world.get_mut(id) {
                            ent.position = Vec3::new(spawn.x, 0.0, spawn.y);
                        }
                        u.hp = u.max_hp;
                        u.mana = u.max_mana;
                        u.alive = true;
                        u.respawn_timer = 0.0;
                        u.stun_timer = 0.0;
                        u.slow_timer = 0.0;
                        u.pending_cast = None;
                        u.waypoints.clear();
                        u.yaw = initial_yaw(map, u.team);
                    }
                }
                continue;
            }

            u.attack_cooldown = (u.attack_cooldown - dt).max(0.0);
            u.stun_timer = (u.stun_timer - dt).max(0.0);
            u.slow_timer = (u.slow_timer - dt).max(0.0);
            for cd in &mut u.ability_cooldowns {
                *cd = (*cd - dt).max(0.0);
            }
            if u.kind == UnitKind::Hero {
                let in_fountain = pos.distance(map.base_pos(u.team)) <= FOUNTAIN_HEAL_RADIUS;
                let mana_regen = if in_fountain {
                    cfg.hero_mana_regen + FOUNTAIN_MANA_REGEN_PER_SEC
                } else {
                    cfg.hero_mana_regen
                };
                u.mana = (u.mana + mana_regen * dt).min(u.max_mana);
                if in_fountain && u.hp < u.max_hp {
                    u.hp = (u.hp + FOUNTAIN_HP_REGEN_PER_SEC * dt).min(u.max_hp);
                }
            }

            if let Some(cast) = &mut u.pending_cast {
                cast.remaining_secs -= dt;
                if cast.remaining_secs <= 0.0
                    && let Some(finished) = u.pending_cast.take()
                    && let Some(p) = u.player
                {
                    completed_casts.push((p, u.team, finished.slot, finished.target));
                }
            }

            if u.stun_timer > 0.0 {
                continue;
            }

            // Acquire deterministic target in range (towers prioritize enemy minions over heroes).
            // Cores and units without offensive capability never acquire targets.
            let mut target: Option<(EntityId, f32, Vec2)> = None;
            if u.kind != UnitKind::Core && u.attack_damage > 0.0 && u.attack_range > 0.0 {
                let mut target_is_minion = false;
                for &(other_id, other_kind, other_team, other_pos, other_radius, other_alive) in
                    &snapshot
                {
                    if !other_alive || other_team == u.team || other_id == id {
                        continue;
                    }
                    let d = (pos.distance(other_pos) - other_radius).max(0.0);
                    if d > u.attack_range {
                        continue;
                    }
                    let is_minion = other_kind == UnitKind::Minion;
                    let better = match target {
                        None => true,
                        Some((_, best_d, _)) => {
                            if u.kind == UnitKind::Tower && is_minion != target_is_minion {
                                is_minion
                            } else {
                                d < best_d
                            }
                        }
                    };
                    if better {
                        target = Some((other_id, d, other_pos));
                        target_is_minion = is_minion;
                    }
                }
            }

            if let Some((target_id, _, target_pos)) = target {
                if u.kind == UnitKind::Tower {
                    tower_targets.push(target_id);
                }
                if u.attack_cooldown <= 0.0 {
                    u.attack_cooldown = match u.kind {
                        UnitKind::Hero => cfg.hero_attack_cooldown,
                        UnitKind::Minion => 1.0,
                        UnitKind::Tower => cfg.tower_cooldown,
                        UnitKind::Core => 1.0,
                    };
                    u.cast_seq = u.cast_seq.wrapping_add(1);
                    let dir = target_pos - pos;
                    if let Some(yaw) = yaw_from_dir(dir.x, dir.y) {
                        u.yaw = yaw;
                    }
                    attacks.push((id, u.team, target_id, u.attack_damage));
                }
            }

            // Move along waypoints if unit can move and (for minions) no target is currently in range.
            let should_move = u.kind != UnitKind::Core
                && u.move_speed > 0.0
                && !u.waypoints.is_empty()
                && (u.kind == UnitKind::Hero || target.is_none());
            if should_move {
                while let Some(&wp) = u.waypoints.first() {
                    if pos.distance(wp) < 0.8 {
                        u.waypoints.remove(0);
                    } else {
                        break;
                    }
                }
                if let Some(&wp) = u.waypoints.first() {
                    let mut desired = (wp - pos).normalize_or_zero();
                    // RVO-style local steering repulsion between moving units.
                    let mut repel = Vec2::ZERO;
                    for &(other_id, other_kind, _, other_pos, _, other_alive) in &snapshot {
                        if other_id == id
                            || !other_alive
                            || matches!(other_kind, UnitKind::Tower | UnitKind::Core)
                        {
                            continue;
                        }
                        let diff = pos - other_pos;
                        let dist = diff.length();
                        if dist > 1e-4 && dist < cfg.avoidance_radius {
                            repel += (diff / dist)
                                * ((cfg.avoidance_radius - dist) / cfg.avoidance_radius);
                        }
                    }
                    desired = (desired + repel * 0.75).normalize_or_zero();
                    let speed_mult = if u.slow_timer > 0.0 {
                        u.slow_factor
                    } else {
                        1.0
                    };
                    let step_vec = desired * (u.move_speed * speed_mult * dt);
                    if let Some(yaw) = yaw_from_dir(step_vec.x, step_vec.y) {
                        u.yaw = yaw;
                    }
                    if let Some(ent) = ctx.world.get_mut(id) {
                        ent.position.x =
                            (ent.position.x + step_vec.x).clamp(-map.half_extent, map.half_extent);
                        ent.position.z =
                            (ent.position.z + step_vec.y).clamp(-map.half_extent, map.half_extent);
                    }
                }
            }
        }

        for target_id in tower_targets {
            if let Some(u) = st.units.get_mut(&target_id) {
                u.tower_aggro = true;
            }
        }

        // 5. Resolve completed ability casts (Blink or AoE Damage).
        for (caster, caster_team, slot, target) in completed_casts {
            let Some(spec) = cfg.abilities.get(slot as usize) else {
                continue;
            };
            let Some(&caster_ent) = st.players.get(&caster) else {
                continue;
            };
            ctx.emit(MobaEvent::AbilityCast {
                caster,
                slot,
                target,
            });
            if let Some(caster_unit) = st.units.get_mut(&caster_ent) {
                caster_unit.cast_seq = caster_unit.cast_seq.wrapping_add(1);
            }

            if spec.effect == AbilityEffect::Blink {
                if let Some(caster_pos3) = ctx.world.get(caster_ent).map(|e| e.position) {
                    let caster_pos = Vec2::new(caster_pos3.x, caster_pos3.z);
                    let diff = target - caster_pos;
                    let dist = diff.length();
                    let clamped = if dist > spec.range && dist > 1e-4 {
                        caster_pos + (diff / dist) * spec.range
                    } else {
                        target
                    };
                    let dest = Vec2::new(
                        clamped.x.clamp(-map.half_extent, map.half_extent),
                        clamped.y.clamp(-map.half_extent, map.half_extent),
                    );
                    if let Some(ent) = ctx.world.get_mut(caster_ent) {
                        ent.position.x = dest.x;
                        ent.position.z = dest.y;
                    }
                    if let Some(caster_unit) = st.units.get_mut(&caster_ent) {
                        caster_unit.waypoints.clear();
                        let move_dir = dest - caster_pos;
                        if let Some(yaw) = yaw_from_dir(move_dir.x, move_dir.y) {
                            caster_unit.yaw = yaw;
                        }
                    }
                }
                continue;
            }

            for &(other_id, _, other_team, other_pos, _, other_alive) in &snapshot {
                if !other_alive || other_team == caster_team {
                    continue;
                }
                if other_pos.distance(target) <= spec.aoe_radius {
                    attacks.push((caster_ent, caster_team, other_id, spec.damage));
                    if let Some(victim) = st.units.get_mut(&other_id) {
                        match spec.status {
                            AbilityStatus::Stun { duration } => {
                                victim.stun_timer = victim.stun_timer.max(duration);
                            }
                            AbilityStatus::Slow { duration, factor } => {
                                victim.slow_timer = victim.slow_timer.max(duration);
                                victim.slow_factor = factor.clamp(0.1, 1.0);
                            }
                            AbilityStatus::None => {}
                        }
                    }
                }
            }
        }

        // 6. Apply damage, deaths, gold & XP bounties, hero leveling, and Core victory.
        let mut despawn_minions = Vec::new();
        for (attacker_id, attacker_team, victim_id, dmg) in attacks {
            let killed = if let Some(v) = st.units.get_mut(&victim_id)
                && v.alive
            {
                v.hp -= dmg;
                if v.hp <= 0.0 {
                    v.hp = 0.0;
                    v.alive = false;
                    if v.kind == UnitKind::Hero {
                        v.respawn_timer = 10.0;
                    }
                    Some((v.kind, v.team))
                } else {
                    None
                }
            } else {
                None
            };

            if let Some((kind, victim_team)) = killed {
                let (gold, xp) = match kind {
                    UnitKind::Hero => (cfg.hero_gold_bounty, cfg.hero_xp_bounty),
                    UnitKind::Minion => {
                        despawn_minions.push(victim_id);
                        (cfg.minion_gold_bounty, cfg.minion_xp_bounty)
                    }
                    UnitKind::Tower => (250, 150),
                    UnitKind::Core => (500, 0),
                };
                if kind == UnitKind::Core && st.winner_team == 0 {
                    st.winner_team = if victim_team == 1 { 2 } else { 1 };
                    st.rematch_timer = cfg.rematch_delay_secs;
                }
                if kind == UnitKind::Hero && (attacker_team as usize) < st.team_kills.len() {
                    st.team_kills[attacker_team as usize] += 1;
                }
                if let Some(att) = st.units.get_mut(&attacker_id)
                    && att.kind == UnitKind::Hero
                {
                    att.gold = att.gold.saturating_add(gold);
                    att.xp = att.xp.saturating_add(xp);
                    while att.level < u8::MAX && att.xp >= u32::from(att.level) * 200 {
                        att.xp -= u32::from(att.level) * 200;
                        att.level += 1;
                        att.max_hp += 80.0;
                        att.hp += 80.0;
                        att.attack_damage += 8.0;
                    }
                }
                ctx.emit(MobaEvent::UnitKilled {
                    killer_team: attacker_team,
                    victim: victim_id,
                    gold_awarded: gold,
                });
            }
        }

        for id in despawn_minions {
            st.units.remove(&id);
            ctx.world.despawn(id);
        }

        emit_hud_snapshots(st, ctx.tick);
    }

    fn write_entity(st: &Self::State, world: &World, e: EntityId, w: &mut FieldWriter) {
        let (Some(ent), Some(u)) = (world.get(e), st.units.get(&e)) else {
            return;
        };
        let hp = if u.alive && u.hp > 0.0 {
            u.hp.ceil() as u32
        } else {
            0
        };
        let owner = u.player.map_or(0, |p| p.0);
        let mana = if u.kind == UnitKind::Hero {
            u.mana
        } else {
            u.max_hp
        };
        w.write_f32(ent.position.x);
        w.write_f32(ent.position.z);
        w.write_u8(u.team);
        w.write_u8(u.kind as u8);
        w.write_u8(u.level);
        w.write_u32(hp);
        w.write_u32(u.gold);
        w.write_u32(owner);
        w.write_f32(u.yaw);
        w.write_f32(mana);
        w.write_u8(u.status_flags());
        w.write_u8(u.cast_seq);
    }

    fn drain_client_payloads(st: &mut Self::State, p: PlayerId) -> Vec<Vec<u8>> {
        st.pending_hud.remove(&p).into_iter().collect()
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct EntityFields {
    pub x: f32,
    pub z: f32,
    pub team: u8,
    pub kind: u8,
    pub level: u8,
    pub hp: u32,
    pub gold: u32,
    pub owner: u32,
    pub yaw: f32,
    pub mana: f32,
    pub status_flags: u8,
    pub cast_seq: u8,
}

pub fn read_entity(r: &mut sim::FieldReader<'_>) -> Option<EntityFields> {
    Some(EntityFields {
        x: r.read_f32()?,
        z: r.read_f32()?,
        team: r.read_u8()?,
        kind: r.read_u8()?,
        level: r.read_u8()?,
        hp: r.read_u32()?,
        gold: r.read_u32()?,
        owner: r.read_u32()?,
        yaw: r.read_f32()?,
        mana: r.read_f32()?,
        status_flags: r.read_u8()?,
        cast_seq: r.read_u8()?,
    })
}

fn accept_command(
    last_cmd_seq: &mut BTreeMap<PlayerId, u16>,
    p: PlayerId,
    input: &MobaInput,
) -> bool {
    if matches!(input.command, MobaCommand::Idle) {
        return false;
    }
    if input.cmd_seq == 0 {
        return true;
    }
    let fresh = last_cmd_seq
        .get(&p)
        .is_none_or(|&prev| (input.cmd_seq.wrapping_sub(prev) as i16) > 0);
    if fresh {
        last_cmd_seq.insert(p, input.cmd_seq);
    }
    fresh
}

fn yaw_from_dir(dx: f32, dz: f32) -> Option<f32> {
    if dx * dx + dz * dz > 1e-6 {
        Some(dx.atan2(-dz))
    } else {
        None
    }
}

fn initial_yaw(map: &MobaMap, team: u8) -> f32 {
    let from = map.base_pos(team);
    let to = map.base_pos(if team == 1 { 2 } else { 1 });
    let dir = to - from;
    yaw_from_dir(dir.x, dir.y).unwrap_or(0.0)
}

fn spawn_structures(st: &mut MobaState, world: &mut World, cfg: &MobaConfig, map: &MobaMap) {
    for tower in &map.towers {
        let pos = Vec2::from_array(tower.position);
        let id = world.spawn(Entity {
            position: Vec3::new(pos.x, 0.0, pos.y),
            rotation: Quat::IDENTITY,
            velocity: Vec3::ZERO,
            owner: None,
            replication: Replication::REPLICATED,
        });
        st.units.insert(
            id,
            MobaUnit {
                kind: UnitKind::Tower,
                team: tower.team,
                player: None,
                lane: tower.lane,
                radius: UnitKind::Tower.radius(),
                hp: cfg.tower_hp,
                max_hp: cfg.tower_hp,
                mana: 0.0,
                max_mana: 0.0,
                move_speed: 0.0,
                attack_damage: cfg.tower_damage,
                attack_range: cfg.tower_range,
                attack_cooldown: 0.0,
                vision_radius: cfg.tower_vision_radius,
                level: 1,
                xp: 0,
                gold: 0,
                alive: true,
                respawn_timer: 0.0,
                stun_timer: 0.0,
                slow_timer: 0.0,
                slow_factor: 0.6,
                yaw: initial_yaw(map, tower.team),
                cast_seq: 0,
                tower_aggro: false,
                ability_cooldowns: [0.0; 4],
                pending_cast: None,
                waypoints: Vec::new(),
                items: Vec::new(),
            },
        );
    }

    // Spawn 1 team Core per team.
    for team in [1_u8, 2_u8] {
        let pos = map.core_pos(team);
        let id = world.spawn(Entity {
            position: Vec3::new(pos.x, 0.0, pos.y),
            rotation: Quat::IDENTITY,
            velocity: Vec3::ZERO,
            owner: None,
            replication: Replication::REPLICATED,
        });
        st.units.insert(
            id,
            MobaUnit {
                kind: UnitKind::Core,
                team,
                player: None,
                lane: 1,
                radius: UnitKind::Core.radius(),
                hp: cfg.core_hp,
                max_hp: cfg.core_hp,
                mana: 0.0,
                max_mana: 0.0,
                move_speed: 0.0,
                attack_damage: 0.0,
                attack_range: 0.0,
                attack_cooldown: 0.0,
                vision_radius: 18.0,
                level: 1,
                xp: 0,
                gold: 0,
                alive: true,
                respawn_timer: 0.0,
                stun_timer: 0.0,
                slow_timer: 0.0,
                slow_factor: 0.6,
                yaw: initial_yaw(map, team),
                cast_seq: 0,
                tower_aggro: false,
                ability_cooldowns: [0.0; 4],
                pending_cast: None,
                waypoints: Vec::new(),
                items: Vec::new(),
            },
        );
    }
}

fn reset_match(st: &mut MobaState, world: &mut World, cfg: &MobaConfig, map: &MobaMap) {
    let to_despawn: Vec<EntityId> = st
        .units
        .iter()
        .filter_map(|(&id, u)| (u.kind != UnitKind::Hero).then_some(id))
        .collect();
    for id in to_despawn {
        st.units.remove(&id);
        world.despawn(id);
    }

    spawn_structures(st, world, cfg, map);

    let hero_ids: Vec<EntityId> = st
        .units
        .iter()
        .filter_map(|(&id, u)| u.player.is_some().then_some(id))
        .collect();
    for id in hero_ids {
        if let Some(u) = st.units.get_mut(&id) {
            u.max_hp = st.hero_base_hp;
            u.hp = st.hero_base_hp;
            u.max_mana = st.hero_base_mana;
            u.mana = st.hero_base_mana;
            u.move_speed = st.hero_base_speed;
            u.attack_damage = st.hero_base_damage;
            u.level = 1;
            u.xp = 0;
            u.gold = st.starting_gold;
            u.items.clear();
            u.ability_cooldowns = [0.0; 4];
            u.attack_cooldown = 0.0;
            u.stun_timer = 0.0;
            u.slow_timer = 0.0;
            u.slow_factor = 0.6;
            u.pending_cast = None;
            u.waypoints.clear();
            u.alive = true;
            u.respawn_timer = 0.0;
            u.tower_aggro = false;
            u.yaw = initial_yaw(map, u.team);
            let spawn = map.base_pos(u.team);
            if let Some(ent) = world.get_mut(id) {
                ent.position = Vec3::new(spawn.x, 0.0, spawn.y);
            }
        }
    }

    st.wave_timer = cfg.wave_interval_secs.min(5.0);
    st.wave_count = 0;
    st.team_kills = [0; 3];
    st.winner_team = 0;
    st.rematch_timer = 0.0;
    st.match_epoch = if st.match_epoch == u16::MAX {
        1
    } else {
        st.match_epoch + 1
    };
}

fn core_hp_pct(st: &MobaState, team: u8) -> u8 {
    st.units
        .values()
        .find(|u| u.kind == UnitKind::Core && u.team == team)
        .map_or(0, |c| {
            if c.alive && c.hp > 0.0 && c.max_hp > 0.0 {
                (c.hp / c.max_hp * 100.0).ceil().clamp(0.0, 100.0) as u8
            } else {
                0
            }
        })
}

fn emit_hud_snapshots(st: &mut MobaState, tick: u64) {
    let team1_core_hp_pct = core_hp_pct(st, 1);
    let team2_core_hp_pct = core_hp_pct(st, 2);
    let periodic = tick.is_multiple_of(15);
    let players: Vec<(PlayerId, EntityId)> = st.players.iter().map(|(&p, &e)| (p, e)).collect();
    for (p, ent_id) in players {
        let Some(u) = st.units.get(&ent_id) else {
            continue;
        };
        let mut items = [0_u16; MAX_INVENTORY_SLOTS];
        for (slot, &item_id) in u.items.iter().take(MAX_INVENTORY_SLOTS).enumerate() {
            items[slot] = item_id;
        }
        let effective_speed = u.move_speed
            * if u.slow_timer > 0.0 {
                u.slow_factor
            } else {
                1.0
            };
        let move_speed_dm = (effective_speed * 10.0)
            .round()
            .clamp(0.0, f32::from(u16::MAX)) as u16;
        let attack_damage = u.attack_damage.round().clamp(0.0, f32::from(u16::MAX)) as u16;
        let status_flags = u.status_flags();
        let mut cooldown_ready_mask = 0_u8;
        for (i, &cd) in u.ability_cooldowns.iter().enumerate() {
            if cd > 0.0 {
                cooldown_ready_mask |= 1 << i;
            }
        }
        let sig = HudDiscreteSig {
            gold: u.gold,
            xp: u.xp,
            team1_kills: st.team_kills[1],
            team2_kills: st.team_kills[2],
            wave_number: st.wave_count,
            items,
            match_epoch: st.match_epoch,
            attack_damage,
            move_speed_dm,
            local_team: u.team,
            winner_team: st.winner_team,
            level: u.level,
            status_flags,
            team1_core_hp_pct,
            team2_core_hp_pct,
            cooldown_ready_mask,
        };
        if periodic || st.last_hud_sig.get(&p) != Some(&sig) {
            st.last_hud_sig.insert(p, sig);
            let snap = MobaHudSnapshot {
                gold: u.gold,
                xp: u.xp,
                team1_kills: st.team_kills[1],
                team2_kills: st.team_kills[2],
                wave_number: st.wave_count,
                max_hp: u.max_hp,
                max_mana: u.max_mana,
                wave_timer_secs: st.wave_timer.max(0.0),
                respawn_timer_secs: u.respawn_timer.max(0.0),
                rematch_timer_secs: st.rematch_timer.max(0.0),
                cooldown_remaining: u.ability_cooldowns,
                items,
                match_epoch: st.match_epoch,
                attack_damage,
                move_speed_dm,
                local_team: u.team,
                winner_team: st.winner_team,
                level: u.level,
                status_flags,
                team1_core_hp_pct,
                team2_core_hp_pct,
            };
            st.pending_hud.insert(p, bitcode::encode(&snap));
        }
    }
}

fn spawn_minion_wave(st: &mut MobaState, world: &mut World, cfg: &MobaConfig, map: &MobaMap) {
    for team in [1_u8, 2_u8] {
        let base = map.base_pos(team);
        for lane in 0..3_u8 {
            for i in 0..cfg.minions_per_lane {
                let offset = Vec2::new(i as f32 * 1.1, lane as f32 * 1.1);
                let spawn = base + offset;
                let id = world.spawn(Entity {
                    position: Vec3::new(spawn.x, 0.0, spawn.y),
                    rotation: Quat::IDENTITY,
                    velocity: Vec3::ZERO,
                    owner: None,
                    replication: Replication::REPLICATED,
                });
                st.units.insert(
                    id,
                    MobaUnit {
                        kind: UnitKind::Minion,
                        team,
                        player: None,
                        lane,
                        radius: UnitKind::Minion.radius(),
                        hp: cfg.minion_hp,
                        max_hp: cfg.minion_hp,
                        mana: 0.0,
                        max_mana: 0.0,
                        move_speed: cfg.minion_speed,
                        attack_damage: cfg.minion_damage,
                        attack_range: 3.5,
                        attack_cooldown: 0.0,
                        vision_radius: cfg.minion_vision_radius,
                        level: 1,
                        xp: 0,
                        gold: 0,
                        alive: true,
                        respawn_timer: 0.0,
                        stun_timer: 0.0,
                        slow_timer: 0.0,
                        slow_factor: 0.6,
                        yaw: initial_yaw(map, team),
                        cast_seq: 0,
                        tower_aggro: false,
                        ability_cooldowns: [0.0; 4],
                        pending_cast: None,
                        waypoints: map.lane_waypoints(team, lane),
                        items: Vec::new(),
                    },
                );
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use std::time::Instant;

    use sim::Sim;

    use super::*;

    #[test]
    fn write_read_entity_roundtrip() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let id = sim.state.players[&PlayerId(1)];
        let core_id = sim
            .state
            .units
            .iter()
            .find_map(|(&eid, u)| (u.kind == UnitKind::Core && u.team == 2).then_some(eid))
            .expect("team 2 core");

        // Mutate yaw, status flags, and cast_seq on hero to verify all 33 bytes round-trip.
        {
            let u = sim.state.units.get_mut(&id).unwrap();
            u.yaw = yaw_from_dir(1.0, 0.0).unwrap();
            u.stun_timer = 1.0;
            u.tower_aggro = true;
            u.cast_seq = 7;
        }
        let mut w = FieldWriter::default();
        sim.write_entity(id, &mut w);
        assert_eq!(w.as_bytes().len(), 33);
        let mut r = sim::FieldReader::new(w.as_bytes());
        let f = read_entity(&mut r).expect("decoded");
        assert!(r.is_empty());
        assert_eq!(f.team, 1);
        assert_eq!(f.kind, UnitKind::Hero as u8);
        assert_eq!(f.level, 1);
        assert_eq!(f.owner, 1);
        assert!((f.yaw - std::f32::consts::FRAC_PI_2).abs() < 1e-5);
        assert!((f.mana - 300.0).abs() < 1e-5);
        assert_eq!(f.status_flags, STATUS_STUNNED | STATUS_TOWER_AGGRO);
        assert_eq!(f.cast_seq, 7);
        assert!(f.hp > 0);
        assert!(read_entity(&mut sim::FieldReader::new(&w.as_bytes()[..6])).is_none());

        // Non-hero structure (Core) carries max_hp in the mana field.
        let mut wc = FieldWriter::default();
        sim.write_entity(core_id, &mut wc);
        assert_eq!(wc.as_bytes().len(), 33);
        let fc = read_entity(&mut sim::FieldReader::new(wc.as_bytes())).expect("decoded core");
        assert_eq!(fc.kind, UnitKind::Core as u8);
        assert_eq!(fc.owner, 0);
        assert!((fc.mana - 3000.0).abs() < 1e-3);
    }

    #[test]
    fn fog_of_war_never_leaks_hidden_enemy_entities() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default()); // team 1
        sim.join(PlayerId(2), &JoinData::default()); // team 2
        let p1 = sim.state.players[&PlayerId(1)];
        let p2 = sim.state.players[&PlayerId(2)];

        // Team 1 hero at (-45, -45), Team 2 hero at (45, 45) -> far outside 18m vision radius.
        sim.world.get_mut(p1).unwrap().position = Vec3::new(-45.0, 0.0, -45.0);
        sim.world.get_mut(p2).unwrap().position = Vec3::new(45.0, 0.0, 45.0);

        let team1_snap = sim.state.build_team_snapshot(&sim.world, 1);
        assert!(team1_snap.iter().any(|(id, _)| *id == p1));
        assert!(
            !team1_snap.iter().any(|(id, _)| *id == p2),
            "fog-hidden enemy hero must never be emitted to team 1 client"
        );

        // Enemy hero walks into Team 1 hero's 18m vision radius -> immediately visible.
        sim.world.get_mut(p2).unwrap().position = Vec3::new(-35.0, 0.0, -45.0);
        let team1_snap_after = sim.state.build_team_snapshot(&sim.world, 1);
        assert!(
            team1_snap_after.iter().any(|(id, _)| *id == p2),
            "enemy hero inside vision radius must become visible"
        );
    }

    #[test]
    fn five_vs_five_with_minion_waves_abilities_items_within_30hz_budget() {
        let mut sim =
            Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 77, 30);
        for p in 1..=10_u32 {
            sim.join(PlayerId(p), &JoinData::default());
        }

        // Tick 0 spawns full minion waves across all 3 lanes for both teams (24 minions + 10 heroes + 6 towers + 2 cores).
        let mut initial_cmds = BTreeMap::new();
        for p in 1..=10_u32 {
            initial_cmds.insert(
                PlayerId(p),
                MobaInput {
                    cmd_seq: 1,
                    command: MobaCommand::BuyItem { item_id: 2 },
                },
            );
        }
        let events = sim.tick(initial_cmds);
        assert!(
            events
                .iter()
                .any(|e| matches!(e, MobaEvent::WaveSpawned { wave_index: 1 }))
        );
        assert!(
            events
                .iter()
                .any(|e| matches!(e, MobaEvent::ItemBought { .. }))
        );

        // Issue click-to-move toward mid lane (0, 0) and run 180 ticks (6 seconds at 30 Hz).
        let mut move_cmds = BTreeMap::new();
        for p in 1..=10_u32 {
            move_cmds.insert(
                PlayerId(p),
                MobaInput {
                    cmd_seq: 2,
                    command: MobaCommand::MoveTo { x_dm: 0, z_dm: 0 },
                },
            );
        }
        sim.tick(move_cmds);

        let start = Instant::now();
        for _ in 0..180 {
            sim.tick(BTreeMap::new());
        }
        let avg_tick_us = start.elapsed().as_micros() / 180;
        // 30 Hz budget is 33,333 us/tick; 5v5 + 24 minions + 6 towers + 2 cores must stay far below budget.
        assert!(
            avg_tick_us < 33_333,
            "5v5 MOBA tick exceeded 30 Hz budget: {avg_tick_us} us/tick"
        );
    }

    #[test]
    fn deterministic_command_log_replay_produces_identical_state() {
        let log: Vec<BTreeMap<PlayerId, MobaInput>> = (0..60_u32)
            .map(|t| {
                let mut m = BTreeMap::new();
                if t == 1 {
                    m.insert(
                        PlayerId(1),
                        MobaInput {
                            cmd_seq: 1,
                            command: MobaCommand::MoveTo { x_dm: 0, z_dm: 0 },
                        },
                    );
                    m.insert(
                        PlayerId(2),
                        MobaInput {
                            cmd_seq: 1,
                            command: MobaCommand::MoveTo { x_dm: 0, z_dm: 0 },
                        },
                    );
                } else if t == 5 {
                    m.insert(
                        PlayerId(1),
                        MobaInput {
                            cmd_seq: 2,
                            command: MobaCommand::CastAbility {
                                slot: 0,
                                x_dm: -400,
                                z_dm: -400,
                            },
                        },
                    );
                }
                m
            })
            .collect();

        let run = || {
            let mut sim =
                Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1337, 30);
            for p in 1..=4_u32 {
                sim.join(PlayerId(p), &JoinData::default());
            }
            for frame in &log {
                sim.tick(frame.clone());
            }
            sim.state.build_team_snapshot(&sim.world, 1)
        };

        assert_eq!(
            run(),
            run(),
            "replaying identical command log must be bit-identical"
        );
    }

    #[test]
    fn cmd_seq_deduplication_wraps_and_advances_during_victory_freeze() {
        let cfg = MobaConfig {
            rematch_delay_secs: 0.2,
            ..MobaConfig::test_fixture()
        };
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), cfg, 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let h1 = sim.state.players[&PlayerId(1)];
        sim.state.units.get_mut(&h1).unwrap().gold = 2000;

        // Sending BuyItem with cmd_seq = u16::MAX twice must execute only once.
        let buy_max = MobaInput {
            cmd_seq: u16::MAX,
            command: MobaCommand::BuyItem { item_id: 2 },
        };
        sim.tick(BTreeMap::from([(PlayerId(1), buy_max)]));
        sim.tick(BTreeMap::from([(PlayerId(1), buy_max)]));
        assert_eq!(sim.state.units[&h1].items, vec![2]);

        // Wrapping u16::MAX -> 1 must be accepted as fresh.
        let buy_wrap = MobaInput {
            cmd_seq: 1,
            command: MobaCommand::BuyItem { item_id: 1 },
        };
        sim.tick(BTreeMap::from([(PlayerId(1), buy_wrap)]));
        assert_eq!(sim.state.units[&h1].items, vec![2, 1]);

        // Enter victory freeze and send cmd_seq = 2 during freeze: must be discarded now AND
        // advance last_cmd_seq so re-sending cmd_seq = 2 after rematch does not fire.
        sim.state.winner_team = 1;
        sim.state.rematch_timer = 0.2;
        let freeze_buy = MobaInput {
            cmd_seq: 2,
            command: MobaCommand::BuyItem { item_id: 2 },
        };
        sim.tick(BTreeMap::from([(PlayerId(1), freeze_buy)]));
        assert_eq!(sim.state.last_cmd_seq.get(&PlayerId(1)), Some(&2));

        // Finish rematch delay.
        for _ in 0..10 {
            sim.tick(BTreeMap::new());
        }
        assert_eq!(sim.state.winner_team, 0);
        assert_eq!(sim.state.match_epoch, 2);
        assert!(sim.state.units[&h1].items.is_empty());

        // Re-sending stale cmd_seq = 2 on rematch tick 1 must be ignored.
        sim.tick(BTreeMap::from([(PlayerId(1), freeze_buy)]));
        assert!(sim.state.units[&h1].items.is_empty());

        // Reconnecting clears last_cmd_seq so a client restarting at cmd_seq = 1 is accepted.
        MobaRules::on_reconnect(&mut sim.state, PlayerId(1));
        assert!(!sim.state.last_cmd_seq.contains_key(&PlayerId(1)));
        let reconnect_buy = MobaInput {
            cmd_seq: 1,
            command: MobaCommand::BuyItem { item_id: 2 },
        };
        sim.tick(BTreeMap::from([(PlayerId(1), reconnect_buy)]));
        assert_eq!(sim.state.units[&h1].items, vec![2]);
        assert_eq!(sim.state.last_cmd_seq.get(&PlayerId(1)), Some(&1));
    }

    #[test]
    fn side_lane_minions_reach_and_damage_enemy_core() {
        let cfg = MobaConfig {
            wave_interval_secs: 999.0,
            ..MobaConfig::test_fixture()
        };
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), cfg, 1, 30);

        // Despawn all towers so top-lane minions have a clear path to enemy Core.
        let towers: Vec<EntityId> = sim
            .state
            .units
            .iter()
            .filter_map(|(&id, u)| (u.kind == UnitKind::Tower).then_some(id))
            .collect();
        for id in towers {
            sim.state.units.remove(&id);
            sim.world.despawn(id);
        }

        // Tick 0 spawns wave 1; despawn team 2 minions and non-top team 1 minions to isolate top lane.
        sim.tick(BTreeMap::new());
        let drop_minions: Vec<EntityId> = sim
            .state
            .units
            .iter()
            .filter_map(|(&id, u)| {
                (u.kind == UnitKind::Minion && (u.team != 1 || u.lane != 0)).then_some(id)
            })
            .collect();
        for id in drop_minions {
            sim.state.units.remove(&id);
            sim.world.despawn(id);
        }

        let team2_core = sim
            .state
            .units
            .iter()
            .find_map(|(&id, u)| (u.kind == UnitKind::Core && u.team == 2).then_some(id))
            .expect("team 2 core");
        let initial_hp = sim.state.units[&team2_core].hp;

        // Top lane path length is ~196m at 4.2 m/s -> ~47s = ~1410 ticks; run 1800 ticks (60s).
        for _ in 0..1800 {
            sim.tick(BTreeMap::new());
        }
        assert!(
            sim.state.units[&team2_core].hp < initial_hp,
            "top-lane minions must reach and damage enemy Core at (46, 46)"
        );
    }

    #[test]
    fn core_destruction_triggers_victory_freeze_and_full_rematch_reset() {
        let cfg = MobaConfig {
            core_hp: 100.0,
            rematch_delay_secs: 0.5,
            wave_interval_secs: 999.0,
            ..MobaConfig::test_fixture()
        };
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), cfg, 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let h1 = sim.state.players[&PlayerId(1)];

        // Move hero 1 next to team 2 Core and give an item + extra level.
        let team2_core = sim
            .state
            .units
            .iter()
            .find_map(|(&id, u)| (u.kind == UnitKind::Core && u.team == 2).then_some(id))
            .expect("team 2 core");
        sim.world.get_mut(h1).unwrap().position = Vec3::new(42.0, 0.0, 46.0);
        {
            let u = sim.state.units.get_mut(&h1).unwrap();
            u.level = 3;
            u.attack_damage = 120.0;
            u.items.push(1);
            u.gold = 999;
        }

        // One attack kills the 100-HP core -> winner_team = 1, rematch_timer = 0.5.
        sim.tick(BTreeMap::new());
        assert!(!sim.state.units[&team2_core].alive);
        assert_eq!(sim.state.winner_team, 1);
        assert!((sim.state.rematch_timer - 0.5).abs() < 1e-4);
        let pos_at_victory = sim.world.get(h1).unwrap().position;

        // During freeze, movement commands must not move the hero.
        sim.tick(BTreeMap::from([(
            PlayerId(1),
            MobaInput {
                cmd_seq: 1,
                command: MobaCommand::MoveTo { x_dm: 0, z_dm: 0 },
            },
        )]));
        assert_eq!(sim.world.get(h1).unwrap().position, pos_at_victory);
        assert_eq!(sim.state.winner_team, 1);

        // Advance past rematch_delay_secs (0.5s = 15 ticks at 30 Hz).
        for _ in 0..20 {
            sim.tick(BTreeMap::new());
        }
        assert_eq!(sim.state.winner_team, 0);
        assert_eq!(sim.state.match_epoch, 2);

        let towers = sim
            .state
            .units
            .values()
            .filter(|u| u.kind == UnitKind::Tower && u.alive)
            .count();
        let cores = sim
            .state
            .units
            .values()
            .filter(|u| u.kind == UnitKind::Core && u.alive)
            .count();
        assert_eq!(towers, 6);
        assert_eq!(cores, 2);

        let u1 = &sim.state.units[&h1];
        assert_eq!(u1.level, 1);
        assert_eq!(u1.gold, 500);
        assert!(u1.items.is_empty());
        assert!((u1.attack_damage - 55.0).abs() < 1e-4);
        let p = sim.world.get(h1).unwrap().position;
        assert!((p.x - (-50.0)).abs() < 1e-4 && (p.z - (-50.0)).abs() < 1e-4);
    }

    #[test]
    fn phase_step_blink_clamps_range_and_map_bounds_with_zero_damage() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        sim.join(PlayerId(2), &JoinData::default());
        let h1 = sim.state.players[&PlayerId(1)];
        let h2 = sim.state.players[&PlayerId(2)];

        // Place hero 1 at (0, 0) with active waypoints, and hero 2 at (9, 0) (blink landing spot).
        sim.world.get_mut(h1).unwrap().position = Vec3::new(0.0, 0.0, 0.0);
        sim.world.get_mut(h2).unwrap().position = Vec3::new(9.0, 0.0, 0.0);
        sim.state.units.get_mut(&h1).unwrap().waypoints = vec![Vec2::new(0.0, 30.0)];
        // Prevent auto-attack during the 2 ticks of windup so we isolate Blink damage = 0.
        sim.state.units.get_mut(&h1).unwrap().attack_cooldown = 10.0;
        sim.state.units.get_mut(&h2).unwrap().attack_cooldown = 10.0;
        let h2_hp_before = sim.state.units[&h2].hp;

        // Click far out-of-range at (50, 0) -> must still cast and clamp to range = 9.0.
        sim.tick(BTreeMap::from([(
            PlayerId(1),
            MobaInput {
                cmd_seq: 1,
                command: MobaCommand::CastAbility {
                    slot: 2,
                    x_dm: 500,
                    z_dm: 0,
                },
            },
        )]));
        // Windup is 0.05s: tick 1 starts cast (0.05 - 0.0333 = 0.0167s left), tick 2 resolves it.
        let pos_before_blink = sim.world.get(h1).unwrap().position;
        sim.tick(BTreeMap::new());
        let pos = sim.world.get(h1).unwrap().position;
        let blink_dist = Vec2::new(pos.x - pos_before_blink.x, pos.z - pos_before_blink.z).length();
        assert!(
            (blink_dist - 9.0).abs() < 0.25,
            "expected blink distance ~= 9.0, got {blink_dist}"
        );
        assert!(pos.x > 8.9 && pos.x <= 9.0 + 1e-3, "got x={}", pos.x);
        assert!(sim.state.units[&h1].waypoints.is_empty());
        assert_eq!(sim.state.units[&h2].hp, h2_hp_before);

        // Blink near map boundary (+58, 0) toward (+80, 0) -> must clamp to map_half_extent (60.0).
        sim.world.get_mut(h1).unwrap().position = Vec3::new(58.0, 0.0, 0.0);
        sim.state.units.get_mut(&h1).unwrap().ability_cooldowns[2] = 0.0;
        sim.tick(BTreeMap::from([(
            PlayerId(1),
            MobaInput {
                cmd_seq: 2,
                command: MobaCommand::CastAbility {
                    slot: 2,
                    x_dm: 800,
                    z_dm: 0,
                },
            },
        )]));
        sim.tick(BTreeMap::new());
        sim.tick(BTreeMap::new());
        let pos_clamped = sim.world.get(h1).unwrap().position;
        assert!((pos_clamped.x - 60.0).abs() < 1e-4);
    }

    #[test]
    fn sapphire_tome_adds_mana_and_caps_cdr_at_40_percent() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let h1 = sim.state.players[&PlayerId(1)];
        sim.world.get_mut(h1).unwrap().position = Vec3::new(0.0, 0.0, 0.0);
        sim.state.units.get_mut(&h1).unwrap().gold = 2000;

        // Buy 3 Sapphire Tomes (3 * 15% = 45% -> capped at 40% CDR, +450 mana).
        for seq in 1..=3_u16 {
            sim.tick(BTreeMap::from([(
                PlayerId(1),
                MobaInput {
                    cmd_seq: seq,
                    command: MobaCommand::BuyItem { item_id: 3 },
                },
            )]));
        }
        let u = &sim.state.units[&h1];
        assert!((u.max_mana - 750.0).abs() < 1e-3);
        assert!((u.mana - 750.0).abs() < 1e-3);

        // Cast Q (base cooldown 4.0s); with 40% CDR cap -> 2.4s (minus 1 tick dt ~= 2.367s).
        sim.tick(BTreeMap::from([(
            PlayerId(1),
            MobaInput {
                cmd_seq: 4,
                command: MobaCommand::CastAbility {
                    slot: 0,
                    x_dm: 50,
                    z_dm: 0,
                },
            },
        )]));
        let cd = sim.state.units[&h1].ability_cooldowns[0];
        let expected = 4.0 * 0.6 - (1.0 / 30.0);
        assert!(
            (cd - expected).abs() < 1e-3,
            "expected capped 40% CDR cooldown ~{expected}, got {cd}"
        );
    }

    #[test]
    fn hud_snapshot_emitted_via_drain_and_bounded_when_undrained() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default());

        // Run 200 ticks without draining -> pending_hud must stay bounded to 1 entry per player.
        for _ in 0..200 {
            sim.tick(BTreeMap::new());
        }
        assert_eq!(sim.state.pending_hud.len(), 1);

        let payloads = MobaRules::drain_client_payloads(&mut sim.state, PlayerId(1));
        assert_eq!(payloads.len(), 1);
        let snap: MobaHudSnapshot = bitcode::decode(&payloads[0]).expect("decode MobaHudSnapshot");
        assert_eq!(snap.gold, 500);
        assert_eq!(snap.local_team, 1);
        assert_eq!(snap.match_epoch, 1);
        assert_eq!(snap.team1_core_hp_pct, 100);
        assert_eq!(snap.team2_core_hp_pct, 100);
        assert!(MobaRules::drain_client_payloads(&mut sim.state, PlayerId(1)).is_empty());
    }

    #[test]
    fn repeated_move_to_along_lane_never_backtracks_to_spawn() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let h1 = sim.state.players[&PlayerId(1)];
        sim.state.wave_timer = 999.0;

        let mut seq = 0_u16;
        let start_p = sim.world.get(h1).unwrap().position;
        let mut prev_dist_to_mid = Vec2::new(start_p.x, start_p.z).length();
        // Re-submit the identical mid-lane destination (0, 0) every 0.25s (8 ticks) for 12s.
        for tick in 0..360_u32 {
            let inputs = if tick % 8 == 0 {
                seq = seq.wrapping_add(1);
                BTreeMap::from([(
                    PlayerId(1),
                    MobaInput {
                        cmd_seq: seq,
                        command: MobaCommand::MoveTo { x_dm: 0, z_dm: 0 },
                    },
                )])
            } else {
                BTreeMap::new()
            };
            sim.tick(inputs);
            let p = sim.world.get(h1).unwrap().position;
            let dist_to_mid = Vec2::new(p.x, p.z).length();
            assert!(
                dist_to_mid <= prev_dist_to_mid + 0.25,
                "hero backtracked away from mid at tick {tick}: dist={dist_to_mid}, prev={prev_dist_to_mid}"
            );
            prev_dist_to_mid = dist_to_mid;
        }
        let final_pos = sim.world.get(h1).unwrap().position;
        let dist_to_mid = Vec2::new(final_pos.x, final_pos.z).length();
        assert!(
            dist_to_mid < 2.0,
            "expected hero to reach mid (0, 0) within 12s, got ({}, {}) dist={dist_to_mid}",
            final_pos.x,
            final_pos.z
        );
    }

    #[test]
    fn fountain_heals_damaged_allied_hero_only_at_own_base() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let h1 = sim.state.players[&PlayerId(1)];

        // Keep only the hero and both Cores (so victory freeze is not triggered) and pause waves.
        sim.state
            .units
            .retain(|&id, u| id == h1 || u.kind == UnitKind::Core);
        sim.state.wave_timer = 999.0;

        // Standing at enemy fountain (50, 50) must not heal a Team 1 hero.
        sim.world.get_mut(h1).unwrap().position = Vec3::new(50.0, 0.0, 50.0);
        sim.state.units.get_mut(&h1).unwrap().hp = 120.0;
        for _ in 0..30 {
            sim.tick(BTreeMap::new());
        }
        assert!((sim.state.units[&h1].hp - 120.0).abs() < 1e-3);

        // Standing within allied fountain (-50, -50) heals back to max_hp.
        sim.world.get_mut(h1).unwrap().position = Vec3::new(-50.0, 0.0, -50.0);
        for _ in 0..150 {
            sim.tick(BTreeMap::new());
        }
        let u = &sim.state.units[&h1];
        assert!((u.hp - u.max_hp).abs() < 1e-3, "got hp={}", u.hp);
    }

    #[test]
    fn max_range_quantized_cast_clamps_onto_range_while_far_cast_is_rejected() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::test_fixture(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let h1 = sim.state.players[&PlayerId(1)];
        sim.world.get_mut(h1).unwrap().position = Vec3::new(0.0, 0.0, 0.0);

        // Far out-of-range Q cast (30m > 14m + 0.75m) must be rejected.
        sim.tick(BTreeMap::from([(
            PlayerId(1),
            MobaInput {
                cmd_seq: 1,
                command: MobaCommand::CastAbility {
                    slot: 0,
                    x_dm: 300,
                    z_dm: 0,
                },
            },
        )]));
        assert!(sim.state.units[&h1].pending_cast.is_none());

        // Boundary Q cast with slight quantization/RTT overshoot (14.4m) must clamp to 14.0m and cast.
        sim.tick(BTreeMap::from([(
            PlayerId(1),
            MobaInput {
                cmd_seq: 2,
                command: MobaCommand::CastAbility {
                    slot: 0,
                    x_dm: 144,
                    z_dm: 0,
                },
            },
        )]));
        let pc = sim.state.units[&h1]
            .pending_cast
            .as_ref()
            .expect("clamped boundary cast accepted");
        assert!((pc.target.x - 14.0).abs() < 1e-3 && pc.target.y.abs() < 1e-3);
    }

    #[test]
    fn config_validate_fixture_and_invalid_cases() {
        let missing_map = MobaConfig {
            map: None,
            ..MobaConfig::test_fixture()
        };
        assert_eq!(missing_map.validate().unwrap_err(), "map: missing");
        assert!(MobaConfig::test_fixture().validate().is_ok());

        let mut cfg = MobaConfig::test_fixture();
        let extra = cfg.abilities[0].clone();
        cfg.abilities.push(extra);
        let err = cfg.validate().unwrap_err();
        assert!(err.contains("abilities"), "unexpected err: {err}");

        let mut cfg = MobaConfig::test_fixture();
        cfg.items[1].id = cfg.items[0].id;
        let err = cfg.validate().unwrap_err();
        assert!(err.contains("items[1].id"), "unexpected err: {err}");
    }

    #[test]
    fn sim_without_map_is_safe_noop() {
        let cfg = MobaConfig {
            map: None,
            ..MobaConfig::test_fixture()
        };
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), cfg, 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        sim.tick(BTreeMap::from([(
            PlayerId(1),
            MobaInput {
                cmd_seq: 1,
                command: MobaCommand::MoveTo {
                    x_dm: 100,
                    z_dm: 100,
                },
            },
        )]));
        assert!(sim.state.units.is_empty());
    }

    #[test]
    fn config_validate_rejects_oversized_bounties_and_starting_gold() {
        assert!(MobaConfig::test_fixture().validate().is_ok());

        for (field, cfg) in [
            (
                "hero_xp_bounty",
                MobaConfig {
                    hero_xp_bounty: MAX_BOUNTY + 1,
                    ..MobaConfig::test_fixture()
                },
            ),
            (
                "minion_xp_bounty",
                MobaConfig {
                    minion_xp_bounty: MAX_BOUNTY + 1,
                    ..MobaConfig::test_fixture()
                },
            ),
            (
                "hero_gold_bounty",
                MobaConfig {
                    hero_gold_bounty: MAX_BOUNTY + 1,
                    ..MobaConfig::test_fixture()
                },
            ),
            (
                "minion_gold_bounty",
                MobaConfig {
                    minion_gold_bounty: MAX_BOUNTY + 1,
                    ..MobaConfig::test_fixture()
                },
            ),
            (
                "starting_gold",
                MobaConfig {
                    starting_gold: MAX_STARTING_GOLD + 1,
                    ..MobaConfig::test_fixture()
                },
            ),
        ] {
            let err = cfg.validate().unwrap_err();
            assert!(err.contains(field), "unexpected err for {field}: {err}");
        }
    }

    fn collect_scalar_leaf_paths(
        val: &toml::Value,
        prefix: &str,
        out: &mut std::collections::BTreeSet<String>,
    ) {
        match val {
            toml::Value::Table(t) => {
                for (k, v) in t {
                    let next = if prefix.is_empty() {
                        k.clone()
                    } else {
                        format!("{prefix}.{k}")
                    };
                    collect_scalar_leaf_paths(v, &next, out);
                }
            }
            toml::Value::Integer(_)
            | toml::Value::Float(_)
            | toml::Value::Boolean(_)
            | toml::Value::String(_) => {
                out.insert(prefix.to_owned());
            }
            other => panic!("unexpected non-scalar serialized field at '{prefix}': {other:?}"),
        }
    }

    fn set_nested(table: &mut toml::Table, path: &str, value: toml::Value) {
        let mut parts = path.split('.');
        let mut cur = table;
        let Some(mut seg) = parts.next() else {
            return;
        };
        for next in parts {
            let sub = cur
                .entry(seg.to_owned())
                .or_insert_with(|| toml::Value::Table(toml::Table::new()))
                .as_table_mut()
                .expect("nested table");
            cur = sub;
            seg = next;
        }
        cur.insert(seg.to_owned(), value);
    }

    #[test]
    fn settings_toml_covers_all_scalar_leaves_and_round_trips() {
        let settings = config::settings::parse(SETTINGS_TOML).expect("parse settings.toml");
        let setting_paths: std::collections::BTreeSet<String> =
            settings.iter().map(|s| s.path.clone()).collect();
        assert_eq!(settings.len(), setting_paths.len());

        let serialized =
            toml::Value::try_from(MobaConfig::test_fixture()).expect("serialize test_fixture");
        let mut config_paths = std::collections::BTreeSet::new();
        collect_scalar_leaf_paths(&serialized, "", &mut config_paths);
        assert_eq!(setting_paths, config_paths);

        let defaults = config::settings::defaults_table(&settings);
        let checked = config::settings::check(&settings, &defaults).expect("check defaults");
        assert!(
            checked.unknown.is_empty(),
            "unexpected unknown keys: {:?}",
            checked.unknown
        );

        let basic: Vec<&str> = settings
            .iter()
            .filter(|s| s.level == config::settings::Level::Basic)
            .map(|s| s.path.as_str())
            .collect();
        assert_eq!(
            basic,
            vec![
                "starting_gold",
                "wave_interval_secs",
                "minions_per_lane",
                "core_hp",
                "rematch_delay_secs",
            ]
        );
    }

    #[test]
    fn settings_toml_numeric_bounds_validate() {
        let settings = config::settings::parse(SETTINGS_TOML).expect("parse settings.toml");
        let defaults = config::settings::defaults_table(&settings);
        let map = Arc::new(MobaMap::test_fixture());

        for s in &settings {
            let (Some(min), Some(max)) = (s.min, s.max) else {
                continue;
            };
            let is_int = matches!(s.default, toml::Value::Integer(_));
            for (bound_name, bound_val) in [("min", min), ("max", max)] {
                let mut table = defaults.clone();
                let val = if is_int {
                    toml::Value::Integer(bound_val as i64)
                } else {
                    toml::Value::Float(bound_val)
                };
                set_nested(&mut table, &s.path, val);
                let checked = config::settings::check(&settings, &table).unwrap_or_else(|e| {
                    panic!("{} {bound_name}={bound_val} failed check: {e}", s.path)
                });
                assert!(checked.unknown.is_empty());
                let mut cfg: MobaConfig = toml::Value::Table(checked.table)
                    .try_into()
                    .unwrap_or_else(|e| {
                        panic!(
                            "{} {bound_name}={bound_val} failed deserialize: {e}",
                            s.path
                        )
                    });
                cfg.map = Some(Arc::clone(&map));
                cfg.validate().unwrap_or_else(|e| {
                    panic!("{} {bound_name}={bound_val} failed validate: {e}", s.path)
                });
            }
        }
    }
}
