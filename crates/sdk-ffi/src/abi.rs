pub use crate::client::PopgunClient;

pub const POPGUN_ABI_VERSION: u32 = 3;
pub const POPGUN_SPACE_NO_MAP: u8 = 2;
pub const POPGUN_MOBA_HUD_SIZE: usize = 80;

pub const POPGUN_MOBA_CMD_MOVE_TO: u8 = 1;
pub const POPGUN_MOBA_CMD_CAST_ABILITY: u8 = 2;
pub const POPGUN_MOBA_CMD_BUY_ITEM: u8 = 3;

pub const POPGUN_MOBA_STATUS_STUNNED: u8 = 1 << 0;
pub const POPGUN_MOBA_STATUS_SLOWED: u8 = 1 << 1;
pub const POPGUN_MOBA_STATUS_CASTING: u8 = 1 << 2;
pub const POPGUN_MOBA_STATUS_TOWER_AGGRO: u8 = 1 << 3;
pub const POPGUN_MOBA_STATUS_DEAD: u8 = 1 << 4;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PopgunEntity {
    pub id: u64,
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub yaw: f32,
    pub pitch: f32,
    pub hp: f32,
    pub shield: f32,
    pub owner: u32,
    pub team: u8,
    pub alive: u8,
    pub is_own: u8,
    pub is_bot: u8,
    pub shot_seq: u8,
    pub weapon: u8,
    pub character: u8,
    pub aux: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PopgunNetStats {
    pub rtt_ms: f64,
    pub packet_loss: f64,
    pub rx_kbps: f64,
    pub tx_kbps: f64,
    pub snapshot_hz: f64,
    pub input_hz: f64,
    pub snapshot_tick: u32,
    pub server_tick_hz: u16,
    pub connected: u8,
    pub connecting: u8,
    pub _pad: [u8; 8],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PopgunObstacle {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub radius: f32,
    pub kind: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PopgunMobaHud {
    pub gold: u32,                    // 0..4
    pub xp: u32,                      // 4..8
    pub team1_kills: u32,             // 8..12
    pub team2_kills: u32,             // 12..16
    pub wave_number: u32,             // 16..20
    pub max_hp: f32,                  // 20..24
    pub max_mana: f32,                // 24..28
    pub wave_timer_secs: f32,         // 28..32
    pub respawn_timer_secs: f32,      // 32..36
    pub rematch_timer_secs: f32,      // 36..40
    pub cooldown_remaining: [f32; 4], // 40..56
    pub items: [u16; 6],              // 56..68
    pub match_epoch: u16,             // 68..70
    pub attack_damage: u16,           // 70..72
    pub move_speed_dm: u16,           // 72..74
    pub local_team: u8,               // 74..75
    pub winner_team: u8,              // 75..76
    pub level: u8,                    // 76..77
    pub status_flags: u8,             // 77..78
    pub team1_core_hp_pct: u8,        // 78..79
    pub team2_core_hp_pct: u8,        // 79..80
}
