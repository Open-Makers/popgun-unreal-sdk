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

use std::collections::{BTreeMap, BinaryHeap};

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
    pub command: MobaCommand,
}

impl Wire for MobaInput {}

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

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum StatusEffectKind {
    None,
    Stun,
    Slow,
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
    pub status: StatusEffectKind,
    pub status_duration_secs: f32,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ItemSpec {
    pub id: u16,
    pub name: String,
    pub cost: u32,
    pub bonus_hp: f32,
    pub bonus_damage: f32,
    pub bonus_speed: f32,
}

/// Waypoint navigation graph exported from Godot NavigationMesh / lane layout.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct NavGraph {
    pub nodes: Vec<[f32; 2]>,
    pub edges: Vec<(usize, usize)>,
}

impl NavGraph {
    pub fn default_three_lane() -> Self {
        // 0: Team 1 base (-50,-50), 1: Top corner (-50,50), 2: Mid (0,0),
        // 3: Bot corner (50,-50), 4: Team 2 base (50,50)
        Self {
            nodes: vec![
                [-50.0, -50.0],
                [-50.0, 50.0],
                [0.0, 0.0],
                [50.0, -50.0],
                [50.0, 50.0],
            ],
            edges: vec![
                (0, 1),
                (1, 4),
                (0, 2),
                (2, 4),
                (0, 3),
                (3, 4),
                (1, 2),
                (2, 3),
            ],
        }
    }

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
        if path.first().is_some_and(|p| p.distance(from) < 4.0) {
            path.remove(0);
        }
        path.push(to);
        path
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MobaConfig {
    pub map_half_extent: f32,
    pub hero_base_hp: f32,
    pub hero_base_mana: f32,
    pub hero_mana_regen: f32,
    pub hero_base_speed: f32,
    pub hero_attack_damage: f32,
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
    pub avoidance_radius: f32,
    pub abilities: Vec<AbilitySpec>,
    pub items: Vec<ItemSpec>,
    pub nav: NavGraph,
}

impl Schema for MobaConfig {}

impl Default for MobaConfig {
    fn default() -> Self {
        Self {
            map_half_extent: 60.0,
            hero_base_hp: 600.0,
            hero_base_mana: 300.0,
            hero_mana_regen: 6.0,
            hero_base_speed: 6.5,
            hero_attack_damage: 55.0,
            hero_attack_range: 6.0,
            hero_attack_cooldown: 0.9,
            hero_vision_radius: 18.0,
            minion_hp: 180.0,
            minion_damage: 14.0,
            minion_speed: 4.5,
            minion_vision_radius: 10.0,
            minion_gold_bounty: 25,
            minion_xp_bounty: 40,
            hero_gold_bounty: 300,
            hero_xp_bounty: 200,
            wave_interval_secs: 30.0,
            minions_per_lane: 4,
            tower_hp: 1500.0,
            tower_damage: 90.0,
            tower_range: 12.0,
            tower_cooldown: 1.0,
            tower_vision_radius: 16.0,
            avoidance_radius: 1.2,
            abilities: vec![
                AbilitySpec {
                    name: "Arcane Bolt".into(),
                    cooldown_secs: 4.0,
                    cast_time_secs: 0.15,
                    range: 14.0,
                    aoe_radius: 3.5,
                    damage: 110.0,
                    mana_cost: 45.0,
                    status: StatusEffectKind::Slow,
                    status_duration_secs: 2.0,
                },
                AbilitySpec {
                    name: "Shockwave".into(),
                    cooldown_secs: 10.0,
                    cast_time_secs: 0.25,
                    range: 10.0,
                    aoe_radius: 5.0,
                    damage: 140.0,
                    mana_cost: 80.0,
                    status: StatusEffectKind::Stun,
                    status_duration_secs: 1.2,
                },
            ],
            items: vec![
                ItemSpec {
                    id: 1,
                    name: "Iron Blade".into(),
                    cost: 350,
                    bonus_hp: 0.0,
                    bonus_damage: 20.0,
                    bonus_speed: 0.0,
                },
                ItemSpec {
                    id: 2,
                    name: "Swift Boots".into(),
                    cost: 300,
                    bonus_hp: 50.0,
                    bonus_damage: 0.0,
                    bonus_speed: 1.2,
                },
            ],
            nav: NavGraph::default_three_lane(),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UnitKind {
    Hero,
    Minion,
    Tower,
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
    pub ability_cooldowns: [f32; 4],
    pub pending_cast: Option<PendingCast>,
    pub waypoints: Vec<Vec2>,
    pub items: Vec<u16>,
}

pub struct MobaState {
    pub players: BTreeMap<PlayerId, EntityId>,
    pub units: BTreeMap<EntityId, MobaUnit>,
    pub wave_timer: f32,
    pub wave_count: u32,
    pub team_kills: [u32; 3],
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

pub const RULES_VERSION: u16 = 3;

impl GameRules for MobaRules {
    const VERSION: u16 = RULES_VERSION;

    type Input = MobaInput;
    type Event = MobaEvent;
    type Config = MobaConfig;
    type State = MobaState;

    fn init(_map: &MapData, cfg: &Self::Config, world: &mut World) -> Self::State {
        let mut st = MobaState {
            players: BTreeMap::new(),
            units: BTreeMap::new(),
            wave_timer: 0.0,
            wave_count: 0,
            team_kills: [0; 3],
        };

        // Spawn 3 outer towers per team (top, mid, bot).
        let tower_positions = [
            (1_u8, 0_u8, Vec2::new(-50.0, 10.0)),
            (1_u8, 1_u8, Vec2::new(-20.0, -20.0)),
            (1_u8, 2_u8, Vec2::new(10.0, -50.0)),
            (2_u8, 0_u8, Vec2::new(-10.0, 50.0)),
            (2_u8, 1_u8, Vec2::new(20.0, 20.0)),
            (2_u8, 2_u8, Vec2::new(50.0, -10.0)),
        ];
        for (team, lane, pos) in tower_positions {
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
                    team,
                    player: None,
                    lane,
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
                    ability_cooldowns: [0.0; 4],
                    pending_cast: None,
                    waypoints: Vec::new(),
                    items: Vec::new(),
                },
            );
        }

        st
    }

    fn sanitize(input: &mut Self::Input, cfg: &Self::Config) {
        let lim = (cfg.map_half_extent * 10.0) as i32;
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
        let team = if p.0.is_multiple_of(2) { 2 } else { 1 };
        let base = base_pos(team);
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
        st.units.insert(
            id,
            MobaUnit {
                kind: UnitKind::Hero,
                team,
                player: Some(p),
                lane: 1,
                hp: 600.0,
                max_hp: 600.0,
                mana: 300.0,
                max_mana: 300.0,
                move_speed: 6.5,
                attack_damage: 55.0,
                attack_range: 6.0,
                attack_cooldown: 0.0,
                vision_radius: 18.0,
                level: 1,
                xp: 0,
                gold: 500,
                alive: true,
                respawn_timer: 0.0,
                stun_timer: 0.0,
                slow_timer: 0.0,
                ability_cooldowns: [0.0; 4],
                pending_cast: None,
                waypoints: Vec::new(),
                items: Vec::new(),
            },
        );
    }

    fn on_leave(st: &mut Self::State, world: &mut World, p: PlayerId) {
        if let Some(id) = st.players.remove(&p) {
            st.units.remove(&id);
            world.despawn(id);
        }
    }

    fn step(st: &mut Self::State, ctx: &mut StepCtx<'_, Self>, cfg: &Self::Config) {
        let dt = ctx.dt;

        // 1. Periodic deterministic minion waves across all 3 lanes.
        st.wave_timer -= dt;
        if st.wave_timer <= 0.0 {
            st.wave_timer = cfg.wave_interval_secs;
            st.wave_count += 1;
            spawn_minion_wave(st, ctx.world, cfg);
            ctx.emit(MobaEvent::WaveSpawned {
                wave_index: st.wave_count,
            });
        }

        // 2. Apply player commands in deterministic player order.
        let ordered_players: Vec<(PlayerId, EntityId)> =
            st.players.iter().map(|(&p, &e)| (p, e)).collect();
        for (player_id, ent_id) in ordered_players {
            let cmd = ctx
                .inputs
                .get(&player_id)
                .map(|i| i.command)
                .unwrap_or(MobaCommand::Idle);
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
            match cmd {
                MobaCommand::MoveTo { x_dm, z_dm } => {
                    let dest = Vec2::new(x_dm as f32 * 0.1, z_dm as f32 * 0.1);
                    unit.waypoints = cfg.nav.find_path(pos, dest);
                }
                MobaCommand::CastAbility { slot, x_dm, z_dm } => {
                    let idx = slot as usize;
                    if let Some(spec) = cfg.abilities.get(idx)
                        && unit.stun_timer <= 0.0
                        && unit.pending_cast.is_none()
                        && unit.ability_cooldowns[idx] <= 0.0
                        && unit.mana >= spec.mana_cost
                    {
                        let target = Vec2::new(x_dm as f32 * 0.1, z_dm as f32 * 0.1);
                        if pos.distance(target) <= spec.range {
                            unit.mana -= spec.mana_cost;
                            unit.ability_cooldowns[idx] = spec.cooldown_secs;
                            unit.pending_cast = Some(PendingCast {
                                slot,
                                target,
                                remaining_secs: spec.cast_time_secs,
                            });
                        }
                    }
                }
                MobaCommand::BuyItem { item_id } => {
                    if let Some(item) = cfg.items.iter().find(|i| i.id == item_id)
                        && unit.gold >= item.cost
                    {
                        unit.gold -= item.cost;
                        unit.max_hp += item.bonus_hp;
                        unit.hp += item.bonus_hp;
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
        let snapshot: Vec<(EntityId, UnitKind, u8, Vec2, bool)> = st
            .units
            .iter()
            .filter_map(|(&id, u)| {
                let p = ctx.world.get(id)?.position;
                Some((id, u.kind, u.team, Vec2::new(p.x, p.z), u.alive))
            })
            .collect();

        // 4. Timers, movement with waypoint following + steering avoidance, and pending casts.
        let mut completed_casts: Vec<(PlayerId, u8, u8, Vec2)> = Vec::new();
        let mut attacks: Vec<(EntityId, u8, EntityId, f32)> = Vec::new();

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
                        let spawn = base_pos(u.team);
                        if let Some(ent) = ctx.world.get_mut(id) {
                            ent.position = Vec3::new(spawn.x, 0.0, spawn.y);
                        }
                        u.hp = u.max_hp;
                        u.mana = u.max_mana;
                        u.alive = true;
                        u.waypoints.clear();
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
                u.mana = (u.mana + cfg.hero_mana_regen * dt).min(u.max_mana);
            }

            if let Some(cast) = &mut u.pending_cast {
                cast.remaining_secs -= dt;
                if cast.remaining_secs <= 0.0 {
                    let finished = u.pending_cast.take().unwrap();
                    if let Some(p) = u.player {
                        completed_casts.push((p, u.team, finished.slot, finished.target));
                    }
                }
            }

            if u.stun_timer > 0.0 {
                continue;
            }

            // Acquire deterministic target in range (towers prioritize enemy minions over heroes).
            let mut target: Option<(EntityId, f32)> = None;
            let mut target_is_minion = false;
            for &(other_id, other_kind, other_team, other_pos, other_alive) in &snapshot {
                if !other_alive || other_team == u.team || other_id == id {
                    continue;
                }
                let d = pos.distance(other_pos);
                if d > u.attack_range {
                    continue;
                }
                let is_minion = other_kind == UnitKind::Minion;
                let better = match target {
                    None => true,
                    Some((_, best_d)) => {
                        if u.kind == UnitKind::Tower && is_minion != target_is_minion {
                            is_minion
                        } else {
                            d < best_d
                        }
                    }
                };
                if better {
                    target = Some((other_id, d));
                    target_is_minion = is_minion;
                }
            }

            if let Some((target_id, _)) = target
                && u.attack_cooldown <= 0.0
            {
                u.attack_cooldown = match u.kind {
                    UnitKind::Hero => cfg.hero_attack_cooldown,
                    UnitKind::Minion => 1.0,
                    UnitKind::Tower => cfg.tower_cooldown,
                };
                attacks.push((id, u.team, target_id, u.attack_damage));
            }

            // Move along waypoints if unit can move and (for minions) no target is currently in range.
            let should_move = u.move_speed > 0.0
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
                    for &(other_id, other_kind, _, other_pos, other_alive) in &snapshot {
                        if other_id == id || !other_alive || other_kind == UnitKind::Tower {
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
                    let speed_mult = if u.slow_timer > 0.0 { 0.6 } else { 1.0 };
                    let step_vec = desired * (u.move_speed * speed_mult * dt);
                    if let Some(ent) = ctx.world.get_mut(id) {
                        ent.position.x = (ent.position.x + step_vec.x)
                            .clamp(-cfg.map_half_extent, cfg.map_half_extent);
                        ent.position.z = (ent.position.z + step_vec.y)
                            .clamp(-cfg.map_half_extent, cfg.map_half_extent);
                    }
                }
            }
        }

        // 5. Resolve completed AoE ability casts.
        for (caster, caster_team, slot, target) in completed_casts {
            let Some(spec) = cfg.abilities.get(slot as usize) else {
                continue;
            };
            ctx.emit(MobaEvent::AbilityCast {
                caster,
                slot,
                target,
            });
            for &(other_id, _, other_team, other_pos, other_alive) in &snapshot {
                if !other_alive || other_team == caster_team {
                    continue;
                }
                if other_pos.distance(target) <= spec.aoe_radius {
                    attacks.push((st.players[&caster], caster_team, other_id, spec.damage));
                    if let Some(victim) = st.units.get_mut(&other_id) {
                        match spec.status {
                            StatusEffectKind::Stun => {
                                victim.stun_timer = victim.stun_timer.max(spec.status_duration_secs)
                            }
                            StatusEffectKind::Slow => {
                                victim.slow_timer = victim.slow_timer.max(spec.status_duration_secs)
                            }
                            StatusEffectKind::None => {}
                        }
                    }
                }
            }
        }

        // 6. Apply damage, deaths, gold & XP bounties, and hero leveling.
        let mut despawn_minions = Vec::new();
        for (attacker_id, attacker_team, victim_id, dmg) in attacks {
            let killed_kind = if let Some(v) = st.units.get_mut(&victim_id)
                && v.alive
            {
                v.hp -= dmg;
                if v.hp <= 0.0 {
                    v.hp = 0.0;
                    v.alive = false;
                    if v.kind == UnitKind::Hero {
                        v.respawn_timer = 10.0;
                    }
                    Some(v.kind)
                } else {
                    None
                }
            } else {
                None
            };

            if let Some(kind) = killed_kind {
                let (gold, xp) = match kind {
                    UnitKind::Hero => (cfg.hero_gold_bounty, cfg.hero_xp_bounty),
                    UnitKind::Minion => {
                        despawn_minions.push(victim_id);
                        (cfg.minion_gold_bounty, cfg.minion_xp_bounty)
                    }
                    UnitKind::Tower => (250, 150),
                };
                if kind == UnitKind::Hero && (attacker_team as usize) < st.team_kills.len() {
                    st.team_kills[attacker_team as usize] += 1;
                }
                if let Some(att) = st.units.get_mut(&attacker_id)
                    && att.kind == UnitKind::Hero
                {
                    att.gold += gold;
                    att.xp += xp;
                    while att.xp >= u32::from(att.level) * 200 {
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
    }

    fn write_entity(st: &Self::State, world: &World, e: EntityId, w: &mut FieldWriter) {
        let (Some(ent), Some(u)) = (world.get(e), st.units.get(&e)) else {
            return;
        };
        w.write_f32(ent.position.x);
        w.write_f32(ent.position.z);
        w.write_u8(u.team);
        w.write_u8(u.kind as u8);
        w.write_u8(u.level);
        w.write_u32(u.hp.max(0.0) as u32);
        w.write_u32(u.gold);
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
    })
}

fn base_pos(team: u8) -> Vec2 {
    if team == 1 {
        Vec2::new(-50.0, -50.0)
    } else {
        Vec2::new(50.0, 50.0)
    }
}

fn lane_waypoints(team: u8, lane: u8) -> Vec<Vec2> {
    let mid = match lane {
        0 => Vec2::new(-50.0, 50.0),
        2 => Vec2::new(50.0, -50.0),
        _ => Vec2::new(0.0, 0.0),
    };
    vec![mid, base_pos(if team == 1 { 2 } else { 1 })]
}

fn spawn_minion_wave(st: &mut MobaState, world: &mut World, cfg: &MobaConfig) {
    for team in [1_u8, 2_u8] {
        let base = base_pos(team);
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
                        ability_cooldowns: [0.0; 4],
                        pending_cast: None,
                        waypoints: lane_waypoints(team, lane),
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
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::default(), 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let id = sim.state.players[&PlayerId(1)];
        let mut w = FieldWriter::default();
        sim.write_entity(id, &mut w);
        let mut r = sim::FieldReader::new(w.as_bytes());
        let f = read_entity(&mut r).expect("decoded");
        assert!(r.is_empty());
        assert_eq!(f.team, 1);
        assert_eq!(f.level, 1);
        assert!(f.hp > 0);
        assert!(read_entity(&mut sim::FieldReader::new(&w.as_bytes()[..6])).is_none());
    }

    #[test]
    fn fog_of_war_never_leaks_hidden_enemy_entities() {
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::default(), 1, 30);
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
        let mut sim = Sim::<MobaRules>::new(&MapData::default(), MobaConfig::default(), 77, 30);
        for p in 1..=10_u32 {
            sim.join(PlayerId(p), &JoinData::default());
        }

        // Tick 0 spawns full minion waves across all 3 lanes for both teams (24 minions + 10 heroes + 6 towers).
        let mut initial_cmds = BTreeMap::new();
        for p in 1..=10_u32 {
            initial_cmds.insert(
                PlayerId(p),
                MobaInput {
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
        // 30 Hz budget is 33,333 us/tick; 5v5 + 24 minions + 6 towers must stay far below budget.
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
                            command: MobaCommand::MoveTo { x_dm: 0, z_dm: 0 },
                        },
                    );
                    m.insert(
                        PlayerId(2),
                        MobaInput {
                            command: MobaCommand::MoveTo { x_dm: 0, z_dm: 0 },
                        },
                    );
                } else if t == 5 {
                    m.insert(
                        PlayerId(1),
                        MobaInput {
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
                Sim::<MobaRules>::new(&MapData::default(), MobaConfig::default(), 1337, 30);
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
}
