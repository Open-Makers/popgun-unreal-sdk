use std::collections::BTreeMap;

use rand_core::SeedableRng;
use rand_pcg::Pcg64;

use crate::EntityId;
use crate::{FieldWriter, GameRules, JoinData, MapData, PlayerId, Resources, StepCtx, World};

/// Fixed-step driver. The caller (server, replayer, test) decides when to call `tick`.
pub struct Sim<R: GameRules> {
    pub world: World,
    pub state: R::State,
    cfg: R::Config,
    tick: u64,
    dt: f32,
    rng: Pcg64,
    resources: Resources,
}

impl<R: GameRules> Sim<R> {
    pub fn new(map: &MapData, cfg: R::Config, seed: u64, tick_hz: u32) -> Self {
        Self::new_at(map, cfg, seed, tick_hz, 0)
    }

    /// Creates a new simulation starting at `start_tick` (used by live `changelevel`
    /// to keep snapshot ticks strictly monotonic across map transitions).
    pub fn new_at(map: &MapData, cfg: R::Config, seed: u64, tick_hz: u32, start_tick: u64) -> Self {
        let mut world = World::default();
        let state = R::init(map, &cfg, &mut world);
        Self {
            world,
            state,
            cfg,
            tick: start_tick,
            dt: 1.0 / tick_hz as f32,
            rng: Pcg64::seed_from_u64(seed),
            resources: Resources::default(),
        }
    }

    pub fn tick_number(&self) -> u64 {
        self.tick
    }

    pub fn dt(&self) -> f32 {
        self.dt
    }

    pub fn resources(&self) -> &Resources {
        &self.resources
    }

    pub fn resources_mut(&mut self) -> &mut Resources {
        &mut self.resources
    }

    /// Disjoint borrow for module hooks: modules may read `&World` and mutate `Resources`,
    /// never mutate `World` directly.
    pub fn hook_parts(&mut self) -> (u64, &World, &mut Resources) {
        (self.tick, &self.world, &mut self.resources)
    }

    pub fn join(&mut self, p: PlayerId, data: &JoinData) {
        R::on_join(&mut self.state, &mut self.world, p, data);
    }

    pub fn leave(&mut self, p: PlayerId) {
        R::on_leave(&mut self.state, &mut self.world, p);
    }

    pub fn reconnect(&mut self, p: PlayerId) {
        R::on_reconnect(&mut self.state, p);
    }

    pub fn snapshot_state(&self) -> Option<Vec<u8>> {
        R::snapshot_state(&self.state, &self.world)
    }

    pub fn restore_state(&mut self, bytes: &[u8]) -> Result<(), String> {
        R::restore_state(&mut self.state, bytes)
    }

    /// Sanitizes `inputs`, advances one fixed `dt` and returns the events emitted.
    pub fn tick(&mut self, mut inputs: BTreeMap<PlayerId, R::Input>) -> Vec<R::Event> {
        for input in inputs.values_mut() {
            R::sanitize(input, &self.cfg);
        }
        let mut events = Vec::new();
        let mut ctx = StepCtx {
            tick: self.tick,
            dt: self.dt,
            world: &mut self.world,
            inputs: &inputs,
            rng: &mut self.rng,
            events: &mut events,
            resources: &mut self.resources,
        };
        R::step(&mut self.state, &mut ctx, &self.cfg);
        self.tick += 1;
        events
    }

    pub fn write_entity(&self, e: EntityId, w: &mut FieldWriter) {
        R::write_entity(&self.state, &self.world, e, w);
    }

    pub fn drain_client_payloads(&mut self, p: PlayerId) -> Vec<Vec<u8>> {
        R::drain_client_payloads(&mut self.state, p)
    }
}

#[cfg(test)]
mod tests {
    use glam::Vec3;
    use rand_core::RngCore;

    use super::*;
    use crate::{Entity, Schema, Wire};

    /// One dot per joined player, driven by its input and nudged by RNG noise.
    struct Dots;

    #[derive(Clone, Default)]
    struct Move(Vec3);
    struct Cfg {
        max_speed: f32,
    }
    impl Wire for Move {}
    impl Wire for u64 {}
    impl Schema for Cfg {}

    impl GameRules for Dots {
        type Input = Move;
        type Event = u64;
        type Config = Cfg;
        type State = BTreeMap<PlayerId, EntityId>;

        fn init(_: &MapData, _: &Cfg, _: &mut World) -> Self::State {
            BTreeMap::new()
        }
        fn sanitize(input: &mut Move, cfg: &Cfg) {
            input.0 = input.0.clamp_length_max(cfg.max_speed);
        }
        fn on_join(st: &mut Self::State, world: &mut World, p: PlayerId, _: &JoinData) {
            let owner = Some(p);
            st.insert(
                p,
                world.spawn(Entity {
                    owner,
                    ..Entity::default()
                }),
            );
        }
        fn on_leave(st: &mut Self::State, world: &mut World, p: PlayerId) {
            if let Some(id) = st.remove(&p) {
                world.despawn(id);
            }
        }
        fn step(st: &mut Self::State, ctx: &mut StepCtx<'_, Self>, _: &Cfg) {
            for (p, id) in st.iter() {
                let input = ctx.inputs.get(p).cloned().unwrap_or_default();
                let jitter = ctx.rng.next_u32() as f32 / u32::MAX as f32;
                if let Some(e) = ctx.world.get_mut(*id) {
                    e.velocity = input.0 + Vec3::splat(jitter);
                    e.position += e.velocity * ctx.dt;
                }
            }
            let roll = ctx.rng.next_u64();
            ctx.emit(roll);
        }
        fn write_entity(_: &Self::State, world: &World, e: EntityId, w: &mut FieldWriter) {
            if let Some(e) = world.get(e) {
                w.write_f32(e.position.x);
            }
        }
    }

    fn run(seed: u64) -> (Vec<Vec3>, Vec<u64>) {
        let mut sim = Sim::<Dots>::new(&MapData::default(), Cfg { max_speed: 5.0 }, seed, 30);
        sim.join(PlayerId(1), &JoinData::default());
        sim.join(PlayerId(2), &JoinData::default());
        let mut all_events = Vec::new();
        for t in 0..100 {
            let inputs = BTreeMap::from([
                (PlayerId(1), Move(Vec3::new(t as f32, 0.0, 1.0))),
                (PlayerId(2), Move(Vec3::new(0.0, -1.0, t as f32))),
            ]);
            all_events.extend(sim.tick(inputs));
        }
        assert_eq!(sim.tick_number(), 100);
        let positions = sim.world.iter().map(|(_, e)| e.position).collect();
        (positions, all_events)
    }

    #[test]
    fn same_seed_and_inputs_give_identical_state_over_100_ticks() {
        assert_eq!(run(42), run(42));
    }

    #[test]
    fn different_seed_diverges() {
        assert_ne!(run(42), run(43));
    }

    #[test]
    fn inputs_are_sanitized_before_step() {
        let mut sim = Sim::<Dots>::new(&MapData::default(), Cfg { max_speed: 1.0 }, 1, 10);
        sim.join(PlayerId(1), &JoinData::default());
        let id = sim.state[&PlayerId(1)];
        sim.tick(BTreeMap::from([(
            PlayerId(1),
            Move(Vec3::new(100.0, 0.0, 0.0)),
        )]));
        let v = sim.world.get(id).map(|e| e.velocity.x).unwrap_or(f32::MAX);
        assert!(v <= 2.0);
    }

    #[test]
    fn leave_despawns_and_old_id_goes_stale() {
        let mut sim = Sim::<Dots>::new(&MapData::default(), Cfg { max_speed: 1.0 }, 1, 30);
        sim.join(PlayerId(1), &JoinData::default());
        let id = sim.state[&PlayerId(1)];
        sim.leave(PlayerId(1));
        sim.join(PlayerId(2), &JoinData::default());
        assert!(sim.world.get(id).is_none());
        assert_eq!(sim.world.len(), 1);
    }

    #[test]
    fn field_writer_reader_roundtrip_and_truncated_input() {
        let mut w = FieldWriter::default();
        w.write_u8(7);
        w.write_u32(0xDEAD_BEEF);
        w.write_f32(-3.25);

        let mut r = crate::FieldReader::new(w.as_bytes());
        assert_eq!(r.remaining(), 9);
        assert!(!r.is_empty());
        assert_eq!(r.read_u8(), Some(7));
        assert_eq!(r.read_u32(), Some(0xDEAD_BEEF));
        assert_eq!(r.read_f32(), Some(-3.25));
        assert!(r.is_empty());
        assert_eq!(r.read_u8(), None);
        assert_eq!(r.read_u32(), None);
        assert_eq!(r.read_f32(), None);

        let mut short = crate::FieldReader::new(&[1, 2, 3]);
        assert_eq!(short.read_u32(), None);
        assert_eq!(short.remaining(), 3);
        assert_eq!(short.read_f32(), None);
        assert_eq!(short.remaining(), 3);
    }

    #[test]
    fn resources_insert_get_get_mut_and_hook_parts() {
        let mut sim = Sim::<Dots>::new(&MapData::default(), Cfg { max_speed: 1.0 }, 1, 30);
        assert!(!sim.resources().contains::<u32>());
        assert_eq!(sim.resources_mut().insert(10u32), None);
        assert!(sim.resources().contains::<u32>());
        assert_eq!(sim.resources().get::<u32>(), Some(&10));
        assert_eq!(sim.resources_mut().insert(20u32), Some(10));

        let (tick, world, resources) = sim.hook_parts();
        assert_eq!(tick, 0);
        assert_eq!(world.len(), 0);
        if let Some(v) = resources.get_mut::<u32>() {
            *v += 5;
        }
        assert_eq!(sim.resources().get::<u32>(), Some(&25));
    }
}
