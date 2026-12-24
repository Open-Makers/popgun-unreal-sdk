//! Wire protocol shared by server and clients.
//!
//! Transport (connection, AEAD, channels) is handled by renet; this crate only
//! defines message payloads. Rules-specific input types are generic over
//! bitcode `Encode`/`Decode`, so `protocol` never depends on `sim`.
//!
//! # Session flow (contract for server, bot and Godot client)
//!
//! 1. The client connects through `net` (netcode token, `DEV_PROTOCOL_ID` in dev).
//! 2. Client → server, ReliableOrdered: [`Control::Hello`].
//! 3. The server validates it with [`Hello::check`] and answers on ReliableOrdered with
//!    [`Control::Welcome`] (and calls `sim.join`) or [`Control::Reject`].
//! 4. [`Control::Ping`] / [`Control::Pong`] go on ReliableOrdered.
//! 5. Every tick the client sends [`Input<I>`] on Unreliable (newest inputs, oldest first,
//!    last one for `tick`). The server buffers per player, uses at most one input per tick
//!    and repeats the last one when none arrives.
//! 6. Every tick the server sends [`FullSnapshot`] on Unreliable to each welcomed client;
//!    entity `data` is the rules' `write_entity` bytes. Messages from clients that have not
//!    been welcomed are ignored.
//! 7. On disconnect the server calls `sim.leave`.
//!
//! | Message          | Direction | Channel         |
//! |------------------|-----------|-----------------|
//! | `Hello`          | C → S     | ReliableOrdered |
//! | `Welcome`/`Reject` | S → C   | ReliableOrdered |
//! | `Ping`           | C → S     | ReliableOrdered |
//! | `Pong`           | S → C     | ReliableOrdered |
//! | `Input<I>`       | C → S     | Unreliable      |
//! | `FullSnapshot`   | S → C     | Unreliable      |

use bitcode::{Decode, DecodeOwned, Encode};

/// Version of the core protocol; bump on any change to the messages below.
pub const CORE_VERSION: u16 = 2;
/// Maximum datagram payload we ever send (stays under typical path MTU).
pub const MAX_PACKET: usize = 1200;
/// Number of most recent inputs carried per packet to survive packet loss.
pub const INPUT_REDUNDANCY: usize = 4;

pub type Tick = u32;

/// Protocol version = core version + rules identity.
#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub struct Hello {
    pub core_version: u16,
    pub rules_name: String,
    pub rules_version: u16,
}

impl Hello {
    /// Checks this client hello against the server's own version.
    pub fn check(&self, server: &Hello) -> Result<(), RejectReason> {
        if self.core_version != server.core_version {
            Err(RejectReason::CoreVersionMismatch)
        } else if self.rules_name != server.rules_name || self.rules_version != server.rules_version
        {
            Err(RejectReason::RulesMismatch)
        } else {
            Ok(())
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Encode, Decode)]
pub enum RejectReason {
    CoreVersionMismatch,
    RulesMismatch,
    ServerFull,
    Unauthorized,
    SessionExpired,
}

#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub struct Welcome {
    pub player_id: u32,
    pub tick_hz: u16,
    pub server_tick: Tick,
    /// Active map identifier (e.g. `"blacktide"` or `"default"`).
    pub map_name: String,
    /// Content hash of the active map (`0` = no hash verification required).
    pub map_hash: u64,
    /// Monotonic map epoch incremented on every live `changelevel`.
    pub map_epoch: u16,
}

/// Handshake, keep-alive, reconnect and resync messages (rules-independent).
#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub enum Control {
    Hello(Hello),
    Welcome(Welcome),
    Reject {
        reason: RejectReason,
    },
    Ping {
        client_time: u32,
    },
    Pong {
        client_time: u32,
        server_tick: Tick,
    },
    Reconnect {
        session_token: [u8; 16],
        last_snapshot_tick: Tick,
    },
    ResyncRequest {
        last_known_tick: Tick,
    },
    /// Optional client-chosen display name (sent before or after `Hello`).
    SetPlayerName {
        name: String,
    },
    /// Client is leaving intentionally (skip reconnect window on the server).
    Leave,
    /// Opaque rules-defined payload (e.g. chunk snapshots, world deltas) on ReliableOrdered.
    RulesData(Vec<u8>),
    /// Server-initiated live map change (`changelevel`) on ReliableOrdered.
    MapChange {
        map_name: String,
        map_hash: u64,
        map_epoch: u16,
        start_tick: Tick,
    },
}

/// Client → server. `inputs` holds the newest inputs, oldest first; the last
/// one belongs to `tick`.
#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub struct Input<I> {
    pub tick: Tick,
    pub ack_snapshot_tick: Tick,
    pub inputs: Vec<I>,
}

#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub struct EntityState {
    pub id: u64,
    /// Bytes produced by the rules' `FieldWriter`.
    pub data: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub struct FullSnapshot {
    pub tick: Tick,
    pub map_epoch: u16,
    pub entities: Vec<EntityState>,
}

/// Server → client delta against an acknowledged baseline tick, including the
/// last client input tick processed for client-side prediction reconciliation.
#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub struct DeltaSnapshot {
    pub tick: Tick,
    pub base_tick: Tick,
    pub ack_input_tick: Tick,
    pub changed: Vec<EntityState>,
    pub removed: Vec<u64>,
}

/// Reliable gameplay event envelope (sequenced for deduplication and ordering).
#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub struct EventEnvelope {
    pub seq: u64,
    pub tick: Tick,
    pub kind: u16,
    pub payload: Vec<u8>,
}

/// Control/management API contract, separated from latency-sensitive UDP gameplay transport.
/// Engine- and genre-independent; serialized over HTTPS/JSON by the control plane.
pub mod management {
    use serde::{Deserialize, Serialize};

    #[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
    pub enum AuthRole {
        Player,
        Editor,
    }

    #[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
    pub struct CreateInstanceRequest {
        pub game_id: String,
        pub rules_name: String,
        pub rules_version: u16,
        pub map: String,
        pub max_players: u32,
        pub tick_hz: u16,
    }

    #[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
    pub struct InstanceSummary {
        pub instance_id: String,
        pub game_id: String,
        pub rules_name: String,
        pub map: String,
        pub endpoint: String,
        pub active_players: u32,
        pub max_players: u32,
        pub config_revision: u64,
    }

    #[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
    pub struct JoinInstanceRequest {
        pub instance_id: String,
        pub role: AuthRole,
        pub invite_code: Option<String>,
    }

    #[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
    pub struct JoinTicket {
        pub instance_id: String,
        pub endpoint: String,
        pub connect_token: Vec<u8>,
        pub session_token: [u8; 16],
        pub role: AuthRole,
        pub expires_at_unix_s: u64,
    }

    #[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
    pub struct LeaveInstanceRequest {
        pub instance_id: String,
        pub session_token: [u8; 16],
    }

    #[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
    pub struct CreateInviteRequest {
        pub instance_id: String,
        pub max_uses: u32,
        pub ttl_secs: u64,
    }

    #[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
    pub struct Invite {
        pub code: String,
        pub instance_id: String,
        pub max_uses: u32,
        pub expires_at_unix_s: u64,
    }

    #[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
    pub struct HealthResponse {
        pub status: String,
        pub core_version: u16,
        pub tick_hz: u16,
        pub active_instances: u32,
        pub active_players: u32,
        pub config_revision: u64,
    }
}

pub type DecodeError = bitcode::Error;

pub fn encode<T: Encode>(message: &T) -> Vec<u8> {
    bitcode::encode(message)
}

pub fn decode<T: DecodeOwned>(bytes: &[u8]) -> Result<T, DecodeError> {
    bitcode::decode(bytes)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Debug, Clone, PartialEq, Encode, Decode)]
    struct TestInput {
        move_axis: i8,
        buttons: u8,
        yaw: i16,
    }

    fn hello() -> Hello {
        Hello {
            core_version: CORE_VERSION,
            rules_name: "test".into(),
            rules_version: 1,
        }
    }

    fn assert_round_trip<T: Encode + DecodeOwned + PartialEq + std::fmt::Debug>(value: T) {
        assert_eq!(decode::<T>(&encode(&value)).unwrap(), value);
    }

    #[test]
    fn control_messages_round_trip() {
        assert_round_trip(Control::Hello(hello()));
        assert_round_trip(Control::Welcome(Welcome {
            player_id: 7,
            tick_hz: 60,
            server_tick: 99,
            map_name: "blacktide".into(),
            map_hash: 0xDEAD_BEEF_CAFE_BABE,
            map_epoch: 1,
        }));
        assert_round_trip(Control::MapChange {
            map_name: "arena_2".into(),
            map_hash: 0x1234_5678_9ABC_DEF0,
            map_epoch: 2,
            start_tick: 100,
        });
        assert_round_trip(Control::Reject {
            reason: RejectReason::ServerFull,
        });
        assert_round_trip(Control::Ping {
            client_time: 123_456,
        });
        assert_round_trip(Control::Pong {
            client_time: 123_456,
            server_tick: 42,
        });
        assert_round_trip(Control::SetPlayerName {
            name: "Maverick".into(),
        });
        assert_round_trip(Control::Leave);
        assert_round_trip(Control::RulesData(vec![1, 2, 3, 4]));
    }

    #[test]
    fn input_round_trips_and_stays_small() {
        let input = Input {
            tick: 1000,
            ack_snapshot_tick: 990,
            inputs: vec![
                TestInput {
                    move_axis: 1,
                    buttons: 3,
                    yaw: -200
                };
                INPUT_REDUNDANCY
            ],
        };
        let bytes = encode(&input);
        println!("Input x4: {} B", bytes.len());
        assert!(bytes.len() < 64, "input packet is {} B", bytes.len());
        assert_eq!(decode::<Input<TestInput>>(&bytes).unwrap(), input);
    }

    #[test]
    fn full_snapshot_round_trips() {
        assert_round_trip(FullSnapshot {
            tick: 5,
            map_epoch: 2,
            entities: vec![
                EntityState {
                    id: 1,
                    data: vec![1, 2, 3],
                },
                EntityState {
                    id: u64::MAX,
                    data: vec![],
                },
            ],
        });
    }

    #[test]
    fn delta_events_and_reconnect_round_trip() {
        assert_round_trip(Control::Reconnect {
            session_token: [0xAB; 16],
            last_snapshot_tick: 120,
        });
        assert_round_trip(Control::ResyncRequest {
            last_known_tick: 118,
        });
        assert_round_trip(Control::Reject {
            reason: RejectReason::Unauthorized,
        });
        assert_round_trip(Control::Reject {
            reason: RejectReason::SessionExpired,
        });
        assert_round_trip(DeltaSnapshot {
            tick: 125,
            base_tick: 120,
            ack_input_tick: 124,
            changed: vec![EntityState {
                id: 42,
                data: vec![9, 8, 7],
            }],
            removed: vec![13, 14],
        });
        assert_round_trip(EventEnvelope {
            seq: 7,
            tick: 125,
            kind: 3,
            payload: vec![1, 2],
        });
    }

    #[test]
    fn version_mismatch_is_rejected() {
        let server = hello();
        assert_eq!(hello().check(&server), Ok(()));
        let old_core = Hello {
            core_version: CORE_VERSION + 1,
            ..hello()
        };
        assert_eq!(
            old_core.check(&server),
            Err(RejectReason::CoreVersionMismatch)
        );
        let other_rules = Hello {
            rules_name: "other".into(),
            ..hello()
        };
        assert_eq!(other_rules.check(&server), Err(RejectReason::RulesMismatch));
        let other_version = Hello {
            rules_version: 2,
            ..hello()
        };
        assert_eq!(
            other_version.check(&server),
            Err(RejectReason::RulesMismatch)
        );
    }

    #[test]
    fn garbage_decodes_to_error_without_panic() {
        let garbage: [&[u8]; 3] = [&[], &[0xFF; 3], &[0xFF; 64]];
        for bytes in garbage {
            assert!(decode::<Control>(bytes).is_err());
            assert!(decode::<FullSnapshot>(bytes).is_err());
            assert!(decode::<Input<TestInput>>(bytes).is_err());
        }
        // Pseudo-random bytes may occasionally be valid; they must only never panic.
        let mut state = 0x9E37_79B9u32;
        for len in 0..128 {
            let bytes: Vec<u8> = (0..len)
                .map(|_| {
                    state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                    (state >> 24) as u8
                })
                .collect();
            let _ = decode::<Control>(&bytes);
            let _ = decode::<FullSnapshot>(&bytes);
        }
    }
}
