//! Deterministic in-memory network simulator for testing latency, jitter,
//! packet loss and reordering without OS socket flakiness.

use std::collections::BTreeMap;
use std::time::Duration;

use rand_core::{RngCore, SeedableRng};
use rand_pcg::Pcg64Mcg;

/// Adverse network profile applied to packets passing through [`NetSim`].
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct NetProfile {
    pub base_latency: Duration,
    pub jitter: Duration,
    /// Drop probability in `0.0..=1.0`.
    pub loss_rate: f64,
    /// Probability of delaying a packet extra so a later packet overtakes it.
    pub reorder_rate: f64,
}

impl Default for NetProfile {
    fn default() -> Self {
        Self {
            base_latency: Duration::ZERO,
            jitter: Duration::ZERO,
            loss_rate: 0.0,
            reorder_rate: 0.0,
        }
    }
}

/// Counters observed by [`NetSim`].
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct SimStats {
    pub sent: u64,
    pub delivered: u64,
    pub dropped: u64,
    pub reordered: u64,
}

/// Deterministic packet channel with configurable latency, jitter, loss and reordering.
pub struct NetSim {
    profile: NetProfile,
    rng: Pcg64Mcg,
    now: Duration,
    next_seq: u64,
    in_flight: BTreeMap<(Duration, u64), Vec<u8>>,
    stats: SimStats,
}

impl NetSim {
    pub fn new(profile: NetProfile, seed: u64) -> Self {
        Self {
            profile,
            rng: Pcg64Mcg::seed_from_u64(seed),
            now: Duration::ZERO,
            next_seq: 0,
            in_flight: BTreeMap::new(),
            stats: SimStats::default(),
        }
    }

    pub fn send(&mut self, payload: Vec<u8>) {
        self.stats.sent += 1;
        if self.roll(self.profile.loss_rate) {
            self.stats.dropped += 1;
            return;
        }
        let mut delay = self.profile.base_latency;
        let jitter_us = self.profile.jitter.as_micros() as u64;
        if jitter_us > 0 {
            delay += Duration::from_micros(self.rng.next_u64() % (jitter_us + 1));
        }
        if self.roll(self.profile.reorder_rate) {
            self.stats.reordered += 1;
            let extra = self.profile.jitter.max(Duration::from_millis(15));
            delay += extra;
        }
        let seq = self.next_seq;
        self.next_seq += 1;
        self.in_flight.insert((self.now + delay, seq), payload);
    }

    /// Advances simulated time by `dt` and returns all packets that arrived by now.
    pub fn advance(&mut self, dt: Duration) -> Vec<Vec<u8>> {
        self.now += dt;
        let mut ready = Vec::new();
        while let Some((&(deliver_at, _), _)) = self.in_flight.first_key_value() {
            if deliver_at > self.now {
                break;
            }
            if let Some((_, payload)) = self.in_flight.pop_first() {
                self.stats.delivered += 1;
                ready.push(payload);
            }
        }
        ready
    }

    pub fn stats(&self) -> SimStats {
        self.stats
    }

    fn roll(&mut self, prob: f64) -> bool {
        if prob <= 0.0 {
            return false;
        }
        if prob >= 1.0 {
            return true;
        }
        let unit = (self.rng.next_u64() as f64) / (u64::MAX as f64);
        unit < prob
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn simulates_latency_loss_jitter_and_reordering_deterministically() {
        let profile = NetProfile {
            base_latency: Duration::from_millis(40),
            jitter: Duration::from_millis(15),
            loss_rate: 0.2,
            reorder_rate: 0.25,
        };
        let run = |seed| {
            let mut sim = NetSim::new(profile, seed);
            let mut out = Vec::new();
            for i in 0..50u8 {
                sim.send(vec![i]);
                out.extend(sim.advance(Duration::from_millis(5)));
            }
            out.extend(sim.advance(Duration::from_secs(1)));
            (out, sim.stats())
        };

        let (a, stats_a) = run(42);
        let (b, stats_b) = run(42);
        assert_eq!(a, b);
        assert_eq!(stats_a, stats_b);
        assert_eq!(stats_a.sent, 50);
        assert!(stats_a.dropped > 0);
        assert!(stats_a.delivered > 0);
        assert_eq!(stats_a.delivered + stats_a.dropped, stats_a.sent);
        assert!(a.windows(2).any(|w| w[0] > w[1]), "expected reordering");
    }
}
