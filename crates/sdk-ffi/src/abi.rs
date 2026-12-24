pub use crate::client::PopgunClient;

pub const POPGUN_ABI_VERSION: u32 = 2;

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
    pub _pad: u8,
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
