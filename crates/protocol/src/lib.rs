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
//! | `MapFile`        | S → C     | ReliableOrdered |
//! | `GameConfig`     | S → C     | ReliableOrdered |
//! | `Ping`           | C → S     | ReliableOrdered |
//! | `Pong`           | S → C     | ReliableOrdered |
//! | `Input<I>`       | C → S     | Unreliable      |
//! | `FullSnapshot`   | S → C     | Unreliable      |

use std::fmt;

use bitcode::{Decode, DecodeOwned, Encode};
use sha2::{Digest, Sha256};

/// Version of the core protocol; bump on breaking changes. New trailing
/// `Control` variants are additive because older decoders return `Err` for
/// them and clients ignore undecodable control messages.
pub const CORE_VERSION: u16 = 2;
/// Maximum datagram payload we ever send (stays under typical path MTU).
pub const MAX_PACKET: usize = 1200;
/// Number of most recent inputs carried per packet to survive packet loss.
pub const INPUT_REDUNDANCY: usize = 4;
/// Maximum downloadable map file size (64 MiB).
pub const MAP_FILE_MAX_SIZE: u32 = 64 * 1024 * 1024;
/// Maximum downloadable map URL length in bytes.
pub const MAP_FILE_MAX_URL_LEN: usize = 512;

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

#[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
pub struct MapFile {
    pub url: String,
    pub sha256: [u8; 32],
    pub size: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MapFileError {
    BadUrl,
    BadSize,
    SizeMismatch,
    HashMismatch,
}

impl fmt::Display for MapFileError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::BadUrl => f.write_str("invalid map file URL"),
            Self::BadSize => f.write_str("invalid map file size"),
            Self::SizeMismatch => f.write_str("map file size mismatch"),
            Self::HashMismatch => f.write_str("map file sha256 mismatch"),
        }
    }
}

impl std::error::Error for MapFileError {}

impl MapFile {
    pub fn new(url: String, bytes: &[u8]) -> Result<Self, MapFileError> {
        let size = u32::try_from(bytes.len()).map_err(|_| MapFileError::BadSize)?;
        let sha256: [u8; 32] = Sha256::digest(bytes).into();
        let file = Self { url, sha256, size };
        file.validate()?;
        Ok(file)
    }

    pub fn validate(&self) -> Result<(), MapFileError> {
        validate_map_file_url(&self.url)?;
        if self.size == 0 || self.size > MAP_FILE_MAX_SIZE {
            return Err(MapFileError::BadSize);
        }
        Ok(())
    }

    pub fn verify(&self, bytes: &[u8]) -> Result<(), MapFileError> {
        if bytes.len() != self.size as usize {
            return Err(MapFileError::SizeMismatch);
        }
        let digest: [u8; 32] = Sha256::digest(bytes).into();
        if digest != self.sha256 {
            return Err(MapFileError::HashMismatch);
        }
        Ok(())
    }
}

pub fn validate_map_file_url(url: &str) -> Result<(), MapFileError> {
    if url.len() > MAP_FILE_MAX_URL_LEN
        || !url
            .bytes()
            .all(|b| b.is_ascii_graphic() && b != b'#' && b != b'\\')
    {
        return Err(MapFileError::BadUrl);
    }
    let (is_http, rest) = if let Some(r) = url.strip_prefix("https://") {
        (false, r)
    } else if let Some(r) = url.strip_prefix("http://") {
        (true, r)
    } else {
        return Err(MapFileError::BadUrl);
    };
    let Some((authority, _)) = rest.split_once('/') else {
        return Err(MapFileError::BadUrl);
    };
    if authority.is_empty() || authority.contains('@') {
        return Err(MapFileError::BadUrl);
    }
    if is_http {
        let (host, port) = if authority.starts_with('[') {
            let Some(end) = authority.find(']') else {
                return Err(MapFileError::BadUrl);
            };
            let after = &authority[end + 1..];
            let port = if after.is_empty() {
                None
            } else if let Some(p) = after.strip_prefix(':') {
                Some(p)
            } else {
                return Err(MapFileError::BadUrl);
            };
            (&authority[..=end], port)
        } else {
            match authority.split_once(':') {
                Some((h, p)) => (h, Some(p)),
                None => (authority, None),
            }
        };
        if !matches!(host, "127.0.0.1" | "localhost" | "[::1]") {
            return Err(MapFileError::BadUrl);
        }
        if let Some(p) = port
            && (p.is_empty() || !p.bytes().all(|b| b.is_ascii_digit()))
        {
            return Err(MapFileError::BadUrl);
        }
    }
    Ok(())
}

/// Maximum canonical `[game]` TOML config payload size sent via [`Control::GameConfig`] (64 KiB).
pub const MAX_GAME_CONFIG_BYTES: usize = 64 * 1024;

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
    /// Server → client on ReliableOrdered right after Welcome/MapChange when the map is downloadable.
    MapFile(MapFile),
    /// Canonical TOML of the server's validated `[game]` rules config, constant for the
    /// instance lifetime, sent on ReliableOrdered after `Welcome` (and `MapFile`) on join
    /// and reconnect.
    GameConfig(String),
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
        assert_round_trip(Control::MapFile(
            MapFile::new("https://fastdl.example.com/maps/arena.pgmap".into(), b"map").unwrap(),
        ));
        assert_round_trip(Control::GameConfig("tick_hz = 60\n".into()));
    }

    #[test]
    fn control_v2_wire_compat() {
        #[derive(Debug, Clone, PartialEq, Eq, Encode, Decode)]
        enum ControlV2 {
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
            SetPlayerName {
                name: String,
            },
            Leave,
            RulesData(Vec<u8>),
            MapChange {
                map_name: String,
                map_hash: u64,
                map_epoch: u16,
                start_tick: Tick,
            },
        }

        let welcome = Welcome {
            player_id: 7,
            tick_hz: 60,
            server_tick: 99,
            map_name: "blacktide".into(),
            map_hash: 0xDEAD_BEEF_CAFE_BABE,
            map_epoch: 1,
        };
        let existing = [
            Control::Hello(hello()),
            Control::Welcome(welcome.clone()),
            Control::Reject {
                reason: RejectReason::ServerFull,
            },
            Control::Ping {
                client_time: 123_456,
            },
            Control::Pong {
                client_time: 123_456,
                server_tick: 42,
            },
            Control::Reconnect {
                session_token: [0xAB; 16],
                last_snapshot_tick: 120,
            },
            Control::ResyncRequest {
                last_known_tick: 118,
            },
            Control::SetPlayerName {
                name: "Maverick".into(),
            },
            Control::Leave,
            Control::RulesData(vec![1, 2, 3, 4]),
            Control::MapChange {
                map_name: "arena_2".into(),
                map_hash: 0x1234_5678_9ABC_DEF0,
                map_epoch: 2,
                start_tick: 100,
            },
        ];

        for msg in existing {
            let bytes = encode(&msg);
            let old: ControlV2 = decode(&bytes).expect("v2 decoder should accept existing variant");
            assert_eq!(encode(&old), bytes);
        }

        let map_file = MapFile::new(
            "https://fastdl.example.com/maps/blacktide.pgmap".into(),
            b"pgmap",
        )
        .unwrap();
        let bytes = encode(&Control::MapFile(map_file));
        assert!(decode::<ControlV2>(&bytes).is_err());

        let game_cfg = Control::GameConfig("speed = 42.0\n".into());
        let game_cfg_bytes = encode(&game_cfg);
        assert!(decode::<ControlV2>(&game_cfg_bytes).is_err());
        assert_eq!(decode::<Control>(&game_cfg_bytes).unwrap(), game_cfg);

        let v2_welcome_bytes = encode(&ControlV2::Welcome(welcome.clone()));
        assert_eq!(
            decode::<Control>(&v2_welcome_bytes).unwrap(),
            Control::Welcome(welcome)
        );
    }

    #[test]
    fn validate_map_file_url_rules() {
        for ok in [
            "https://fastdl.example.com/maps/arena.pgmap",
            "http://127.0.0.1:8000/maps/a.pgmap",
            "http://localhost/x",
            "http://[::1]:8000/x",
            "http://[::1]/x",
        ] {
            assert_eq!(validate_map_file_url(ok), Ok(()), "expected ok: {ok}");
        }

        let too_long = format!(
            "https://fastdl.example.com/{}",
            "a".repeat(MAP_FILE_MAX_URL_LEN)
        );
        for bad in [
            "http://example.com/x",
            "ftp://x/y",
            "https://user:pw@h/x",
            "https://h/x#f",
            "https://h/a b",
            "https://h",
            "https://h/a\\b",
            "http://127.0.0.1.evil.com/x",
            too_long.as_str(),
        ] {
            assert_eq!(
                validate_map_file_url(bad),
                Err(MapFileError::BadUrl),
                "expected BadUrl: {bad}"
            );
        }
    }

    #[test]
    fn map_file_new_and_verify() {
        let url = "https://fastdl.example.com/maps/arena.pgmap".to_string();
        assert_eq!(MapFile::new(url.clone(), b""), Err(MapFileError::BadSize));

        let file = MapFile::new(url, b"hello map").unwrap();
        assert_eq!(file.size, 9);
        assert_eq!(file.verify(b"hello map"), Ok(()));
        assert_eq!(file.verify(b"hello"), Err(MapFileError::SizeMismatch));
        assert_eq!(file.verify(b"hello ma!"), Err(MapFileError::HashMismatch));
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
