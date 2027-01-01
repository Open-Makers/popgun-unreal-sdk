//! Deterministic voxel/building chunk grid with RLE wire compression,
//! placed-block bitsets for structural stability, and atomic dirty-chunk persistence.

use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::fs;
use std::path::Path;
use std::sync::Arc;

use bitcode::{Decode, Encode};
use thiserror::Error;

use crate::map::SurvivalMap;

pub const CHUNK_SIZE: usize = 16;
pub const CHUNK_HEIGHT: usize = 128;
pub const CHUNK_VOLUME: usize = CHUNK_SIZE * CHUNK_SIZE * CHUNK_HEIGHT;
pub const PLACED_BYTES: usize = CHUNK_VOLUME / 8;
pub const SEA_LEVEL: u8 = 63;

/// Non-placeable gear & food item IDs stored in the same `BTreeMap<u8, u32>` inventory.
pub const ITEM_CUTLASS: u8 = 101;
pub const ITEM_FLINTLOCK: u8 = 102;
pub const ITEM_TOOL: u8 = 103;
pub const ITEM_PROVISIONS: u8 = 104;

/// Block / item material id shared between terrain, building, and inventory.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, Hash, Encode, Decode)]
pub struct BlockId(pub u8);

impl BlockId {
    pub const AIR: Self = Self(0);
    pub const DIRT: Self = Self(1);
    pub const STONE: Self = Self(2);
    pub const WOOD: Self = Self(3);
    pub const ORE: Self = Self(4);
    pub const WALL: Self = Self(5);
    pub const WORKBENCH: Self = Self(6);
    pub const GRASS: Self = Self(7);
    pub const WATER: Self = Self(8);
    pub const LEAVES: Self = Self(9);
    pub const PLANKS: Self = Self(10);
    pub const TORCH: Self = Self(11);
    pub const SAND: Self = Self(12);
    pub const CORAL: Self = Self(13);
    pub const COCONUT: Self = Self(14);
    pub const THATCH: Self = Self(15);
    pub const SAIL: Self = Self(16);
    pub const CHEST: Self = Self(17);
    pub const CANNON: Self = Self(18);
    pub const BEDROCK: Self = Self(19);

    pub const fn is_solid(self) -> bool {
        !matches!(self.0, 0 | 8 | 11)
    }

    /// Rock that only a pickaxe can break.
    pub const fn needs_pickaxe(self) -> bool {
        matches!(self.0, 2 | 4)
    }

    pub const fn is_breakable(self) -> bool {
        matches!(self.0, 1..=7 | 9..=12 | 14..=16 | 18)
    }

    pub const fn is_placeable(self) -> bool {
        matches!(self.0, 1..=7 | 9..=12 | 15..=16 | 18)
    }

    pub const fn is_structural(self) -> bool {
        matches!(self.0, 3 | 5 | 6 | 10 | 15 | 16 | 18)
    }

    pub const fn drop_item(self) -> Option<Self> {
        match self.0 {
            0 | 8 | 13 | 17 | 19 => None,
            7 => Some(Self::DIRT),
            _ => Some(self),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum IslandBiome {
    DeepOcean,
    CoralReef,
    Lagoon,
    Beach,
    PalmGrove,
    Jungle,
    Mountain,
    Stream,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash, Encode, Decode)]
pub struct ChunkCoord {
    pub cx: i32,
    pub cz: i32,
}

impl ChunkCoord {
    #[inline]
    pub const fn chebyshev_dist(self, other: Self) -> i32 {
        let dx = (self.cx - other.cx).abs();
        let dz = (self.cz - other.cz).abs();
        if dx > dz { dx } else { dz }
    }

    #[inline]
    pub const fn dist_sq(self, other: Self) -> i64 {
        let dx = (self.cx - other.cx) as i64;
        let dz = (self.cz - other.cz) as i64;
        dx * dx + dz * dz
    }
}

#[derive(Debug, Error, PartialEq, Eq)]
pub enum ChunkError {
    #[error("invalid RLE stream: {0}")]
    InvalidRle(&'static str),
    #[error("invalid placed bitset length {0} (expected {PLACED_BYTES})")]
    InvalidPlacedBits(usize),
    #[error("unsupported save schema version {0} (expected {1})")]
    UnsupportedSchemaVersion(u32, u32),
    #[error(
        "world save map_hash mismatch: save has 0x{saved:016x}, active map has 0x{expected:016x}"
    )]
    MapHashMismatch { saved: u64, expected: u64 },
    #[error(
        "world save world_seed mismatch: save has {saved}, configured world_seed is {expected}"
    )]
    WorldSeedMismatch { saved: u64, expected: u64 },
    #[error("cannot restore world save without an active survival map")]
    MissingMap,
    #[error("storage io error: {0}")]
    Io(String),
    #[error("codec error: {0}")]
    Codec(String),
}

/// Converts world block coordinates into `(ChunkCoord, lx, ly, lz)` using Euclidean
/// division so negative coordinates map to negative chunks.
pub fn world_to_chunk(wx: i32, wy: i32, wz: i32) -> Option<(ChunkCoord, u8, u8, u8)> {
    if !(0..CHUNK_HEIGHT as i32).contains(&wy) {
        return None;
    }
    let size = CHUNK_SIZE as i32;
    let cx = wx.div_euclid(size);
    let cz = wz.div_euclid(size);
    let lx = wx.rem_euclid(size) as u8;
    let lz = wz.rem_euclid(size) as u8;
    Some((ChunkCoord { cx, cz }, lx, wy as u8, lz))
}

#[inline]
pub fn local_index(lx: u8, ly: u8, lz: u8) -> usize {
    (ly as usize) * CHUNK_SIZE * CHUNK_SIZE + (lz as usize) * CHUNK_SIZE + (lx as usize)
}

/// Encodes a flat `CHUNK_VOLUME` block slice as `(run_len: u8, block_id: u8)` pairs.
pub fn encode_rle(blocks: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(128);
    let mut i = 0;
    while i < blocks.len() {
        let val = blocks[i];
        let mut run: usize = 1;
        while i + run < blocks.len() && blocks[i + run] == val && run < 255 {
            run += 1;
        }
        out.push(run as u8);
        out.push(val);
        i += run;
    }
    out
}

/// Decodes an RLE stream back into exactly `CHUNK_VOLUME` bytes.
pub fn decode_rle(rle: &[u8]) -> Result<Vec<u8>, ChunkError> {
    if !rle.len().is_multiple_of(2) {
        return Err(ChunkError::InvalidRle("odd byte count"));
    }
    let mut out = Vec::with_capacity(CHUNK_VOLUME);
    let (pairs, _) = rle.as_chunks::<2>();
    for &[run_u8, block] in pairs {
        let run = run_u8 as usize;
        if run == 0 {
            return Err(ChunkError::InvalidRle("zero run length"));
        }
        if out.len() + run > CHUNK_VOLUME {
            return Err(ChunkError::InvalidRle("overflows chunk volume"));
        }
        out.resize(out.len() + run, block);
    }
    if out.len() != CHUNK_VOLUME {
        return Err(ChunkError::InvalidRle("incomplete chunk volume"));
    }
    Ok(out)
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Chunk {
    pub blocks: Vec<u8>,
    pub placed: Vec<u8>,
    pub revision: u64,
    pub dirty: bool,
}

impl Chunk {
    pub fn generate(coord: ChunkCoord, seed: u64, map: &SurvivalMap) -> Self {
        let mut blocks = vec![BlockId::AIR.0; CHUNK_VOLUME];
        for lz in 0..CHUNK_SIZE as u8 {
            for lx in 0..CHUNK_SIZE as u8 {
                let wx = coord.cx * CHUNK_SIZE as i32 + lx as i32;
                let wz = coord.cz * CHUNK_SIZE as i32 + lz as i32;
                let (h, biome) = island_column_info(wx, wz, seed, map);
                let min_neighbor_h = [
                    island_column_info(wx - 1, wz, seed, map).0,
                    island_column_info(wx + 1, wz, seed, map).0,
                    island_column_info(wx, wz - 1, seed, map).0,
                    island_column_info(wx, wz + 1, seed, map).0,
                ]
                .into_iter()
                .min()
                .unwrap_or(h);
                for ly in 0..=h {
                    let id = if ly == 0 {
                        BlockId::BEDROCK
                    } else if is_cave_air(wx, ly, wz, h, min_neighbor_h, biome, seed, map) {
                        BlockId::AIR
                    } else if biome == IslandBiome::CoralReef && ly == h {
                        if hash_coords(wx, 31, wz, seed) % 5 <= 2 {
                            BlockId::CORAL
                        } else {
                            BlockId::SAND
                        }
                    } else if biome == IslandBiome::Mountain && ly + 3 >= h && h >= SEA_LEVEL + 14 {
                        if hash_coords(wx, ly as i32, wz, seed).is_multiple_of(13) {
                            BlockId::ORE
                        } else {
                            BlockId::STONE
                        }
                    } else if ly + 3 < h {
                        let deep_ore_vein = ly < SEA_LEVEL.saturating_sub(8)
                            && trilinear_noise(wx, ly as i32, wz, 5, seed ^ 0x0FE0_5555, 100) > 77;
                        if deep_ore_vein || hash_coords(wx, ly as i32, wz, seed).is_multiple_of(21)
                        {
                            BlockId::ORE
                        } else {
                            BlockId::STONE
                        }
                    } else if matches!(
                        biome,
                        IslandBiome::Beach
                            | IslandBiome::Lagoon
                            | IslandBiome::CoralReef
                            | IslandBiome::DeepOcean
                    ) {
                        BlockId::SAND
                    } else if biome == IslandBiome::Stream {
                        if h >= SEA_LEVEL + 8 {
                            BlockId::STONE
                        } else {
                            BlockId::SAND
                        }
                    } else if ly < h {
                        BlockId::DIRT
                    } else if biome == IslandBiome::Mountain && h >= SEA_LEVEL + 12 {
                        BlockId::STONE
                    } else {
                        BlockId::GRASS
                    };
                    blocks[local_index(lx, ly, lz)] = id.0;
                }

                if h < SEA_LEVEL {
                    for ly in (h + 1)..=SEA_LEVEL {
                        blocks[local_index(lx, ly, lz)] = BlockId::WATER.0;
                    }
                } else if biome == IslandBiome::Stream && (h as usize + 1) < CHUNK_HEIGHT {
                    blocks[local_index(lx, h + 1, lz)] = BlockId::WATER.0;
                }

                // Seamless cross-chunk palms, coconuts, jungle trees, boulders, and grounded shipwreck.
                let start_y = (h.max(SEA_LEVEL.saturating_sub(2)) as usize).min(CHUNK_HEIGHT - 1);
                let end_y = ((h as usize) + 12).min(CHUNK_HEIGHT - 1);
                for ly_usize in start_y..=end_y {
                    let ly = ly_usize as u8;
                    if let Some(wreck_blk) = shipwreck_block_at(wx, ly as i32, wz, map) {
                        blocks[local_index(lx, ly, lz)] = wreck_blk.0;
                    } else if blocks[local_index(lx, ly, lz)] == BlockId::AIR.0
                        && let Some(tree_blk) = tree_block_at(wx, ly as i32, wz, seed, map)
                    {
                        blocks[local_index(lx, ly, lz)] = tree_blk.0;
                    }
                }
                if matches!(biome, IslandBiome::PalmGrove | IslandBiome::Jungle)
                    && h >= SEA_LEVEL + 3
                    && (h as usize + 1) < CHUNK_HEIGHT
                    && blocks[local_index(lx, h + 1, lz)] == BlockId::AIR.0
                    && map.stream_dist_sq(wx, wz) > map.stream.clearance_radius_sq
                    && hash_coords(wx, 53, wz, seed).is_multiple_of(59)
                {
                    let outcrop = if hash_coords(wx, 59, wz, seed).is_multiple_of(3) {
                        BlockId::ORE
                    } else {
                        BlockId::STONE
                    };
                    blocks[local_index(lx, h + 1, lz)] = outcrop.0;
                }
            }
        }
        Self {
            blocks,
            placed: vec![0u8; PLACED_BYTES],
            revision: 0,
            dirty: false,
        }
    }

    pub fn get(&self, lx: u8, ly: u8, lz: u8) -> BlockId {
        BlockId(self.blocks[local_index(lx, ly, lz)])
    }

    pub fn is_placed(&self, lx: u8, ly: u8, lz: u8) -> bool {
        let idx = local_index(lx, ly, lz);
        (self.placed[idx / 8] & (1u8 << (idx % 8))) != 0
    }

    pub fn set(&mut self, lx: u8, ly: u8, lz: u8, block: BlockId, placed: bool) {
        let idx = local_index(lx, ly, lz);
        self.blocks[idx] = block.0;
        let mask = 1u8 << (idx % 8);
        if placed && block.is_solid() {
            self.placed[idx / 8] |= mask;
        } else {
            self.placed[idx / 8] &= !mask;
        }
        self.revision = self.revision.saturating_add(1);
        self.dirty = true;
    }

    pub fn to_snapshot_msg(&self, coord: ChunkCoord) -> WorldMsg {
        WorldMsg::ChunkSnapshot {
            coord,
            revision: self.revision,
            rle_blocks: encode_rle(&self.blocks),
        }
    }
}

/// Wire messages carried inside `protocol::Control::RulesData(Vec<u8>)`.
#[derive(Clone, Debug, PartialEq, Eq, Encode, Decode)]
pub enum WorldMsg {
    ChunkSnapshot {
        coord: ChunkCoord,
        revision: u64,
        rle_blocks: Vec<u8>,
    },
    BlockDelta {
        wx: i32,
        wy: i32,
        wz: i32,
        block: u8,
        revision: u64,
    },
    InventorySync {
        items: Vec<(u8, u32)>,
    },
    ActionAck {
        seq: u16,
    },
    /// Full contents of the chest `pos` a viewer has open; `rev` guards transfers against stale views.
    ChestSync {
        pos: (i32, i32, i32),
        rev: u32,
        ticket: u16,
        items: Vec<(u8, u32)>,
    },
    /// The viewer's open chest is gone (closed, too far, destroyed, or the player died).
    /// `ticket` is the client's open request it belongs to, so a late close of an older
    /// session cannot clear a newer one.
    ChestClosed {
        ticket: u16,
    },
    /// Whether anyone has the chest open; position only, so bystanders learn nothing about contents.
    ChestLid {
        pos: (i32, i32, i32),
        open: bool,
    },
    IslandState {
        weather: u8,
        wind_pct: u8,
        settlement_tier: u8,
        ships_anchored: u8,
        harbor_pts: u16,
        shipyard_pts: u16,
        town_pts: u16,
        sheltered: bool,
        time_permille: u16,
        debris_seq: u8,
    },
}

impl WorldMsg {
    pub fn encode(&self) -> Vec<u8> {
        bitcode::encode(self)
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, ChunkError> {
        bitcode::decode(bytes).map_err(|e| ChunkError::Codec(e.to_string()))
    }
}

/// Saved representation of a single modified chunk (dirty-only persistence).
#[derive(Clone, Debug, PartialEq, Eq, Encode, Decode)]
pub struct SavedChunk {
    pub coord: ChunkCoord,
    pub revision: u64,
    pub rle_blocks: Vec<u8>,
    pub placed_bits: Vec<u8>,
}

/// Saved per-player state keyed by player name in `WorldSave`.
#[derive(Clone, Debug, PartialEq, Encode, Decode)]
pub struct SavedPlayer {
    pub position: [f32; 3],
    pub hp: f32,
    pub stamina: f32,
    pub inventory: BTreeMap<u8, u32>,
}

/// Chest contents keyed by block coordinate; empty chests stay listed so they never refill.
pub type ChestMap = BTreeMap<(i32, i32, i32), BTreeMap<u8, u32>>;

/// Atomic whole-world save payload written off the tick loop.
#[derive(Clone, Debug, PartialEq, Encode, Decode)]
pub struct WorldSave {
    pub schema_version: u32,
    pub map_hash: u64,
    pub world_seed: u64,
    pub dirty_chunks: Vec<SavedChunk>,
    pub saved_players: BTreeMap<String, SavedPlayer>,
    pub chests: ChestMap,
}

impl WorldSave {
    pub const SCHEMA_VERSION: u32 = 6;

    pub fn encode(&self) -> Vec<u8> {
        bitcode::encode(self)
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, ChunkError> {
        let save: Self = bitcode::decode(bytes).map_err(|e| ChunkError::Codec(e.to_string()))?;
        if save.schema_version != Self::SCHEMA_VERSION {
            return Err(ChunkError::UnsupportedSchemaVersion(
                save.schema_version,
                Self::SCHEMA_VERSION,
            ));
        }
        Ok(save)
    }

    pub fn save_to_file(&self, path: &Path) -> Result<(), ChunkError> {
        write_atomic(path, &self.encode())
    }

    pub fn load_from_file(path: &Path) -> Result<Self, ChunkError> {
        let bytes = fs::read(path).map_err(|e| ChunkError::Io(e.to_string()))?;
        Self::decode(&bytes)
    }
}

/// Atomically writes `bytes` to `path` via temp file + fsync + rename.
pub fn write_atomic(path: &Path, bytes: &[u8]) -> Result<(), ChunkError> {
    use std::io::Write;
    if let Some(parent) = path.parent()
        && !parent.as_os_str().is_empty()
    {
        fs::create_dir_all(parent).map_err(|e| ChunkError::Io(e.to_string()))?;
    }
    let tmp = path.with_extension("tmp");
    {
        let mut file = fs::File::create(&tmp).map_err(|e| ChunkError::Io(e.to_string()))?;
        file.write_all(bytes)
            .map_err(|e| ChunkError::Io(e.to_string()))?;
        file.sync_all().map_err(|e| ChunkError::Io(e.to_string()))?;
    }
    fs::rename(&tmp, path).map_err(|e| ChunkError::Io(e.to_string()))?;
    #[cfg(unix)]
    if let Some(parent) = path.parent()
        && !parent.as_os_str().is_empty()
        && let Ok(dir) = fs::File::open(parent)
    {
        let _ = dir.sync_all();
    }
    Ok(())
}

/// Fixed-radius in-memory chunk grid (deterministic `BTreeMap` iteration).
#[derive(Clone, Debug)]
pub struct ChunkWorld {
    pub world_seed: u64,
    pub radius_chunks: i32,
    map: Option<Arc<SurvivalMap>>,
    chunks: BTreeMap<ChunkCoord, Chunk>,
}

const NEIGHBORS_6: [(i32, i32, i32); 6] = [
    (1, 0, 0),
    (-1, 0, 0),
    (0, 1, 0),
    (0, -1, 0),
    (0, 0, 1),
    (0, 0, -1),
];

impl ChunkWorld {
    /// Creates an empty client-side chunk mirror without a generator preset.
    pub fn empty(world_seed: u64) -> Self {
        Self {
            world_seed,
            radius_chunks: 0,
            map: None,
            chunks: BTreeMap::new(),
        }
    }

    /// Creates an empty chunk grid whose chunks are generated lazily via `ensure_chunk`.
    pub fn empty_with_map(world_seed: u64, map: Arc<SurvivalMap>) -> Self {
        Self {
            world_seed,
            radius_chunks: 0,
            map: Some(map),
            chunks: BTreeMap::new(),
        }
    }

    pub fn new(world_seed: u64, radius_chunks: i32, map: Arc<SurvivalMap>) -> Self {
        let r = radius_chunks.clamp(0, 8);
        let mut chunks = BTreeMap::new();
        for cz in -r..=r {
            for cx in -r..=r {
                let coord = ChunkCoord { cx, cz };
                chunks.insert(coord, Chunk::generate(coord, world_seed, &map));
            }
        }
        Self {
            world_seed,
            radius_chunks: r,
            map: Some(map),
            chunks,
        }
    }

    pub fn map(&self) -> Option<&SurvivalMap> {
        self.map.as_deref()
    }

    /// Updates the seed and evicts all non-dirty chunks so subsequent generation uses the new seed.
    pub fn reset_seed(&mut self, seed: u64) {
        self.world_seed = seed;
        self.chunks.retain(|_, c| c.dirty);
    }

    /// Lazily generates and caches the chunk at `coord` if not already loaded.
    /// No-op when no generator preset is attached.
    pub fn ensure_chunk(&mut self, coord: ChunkCoord) {
        let Some(map) = &self.map else {
            return;
        };
        self.chunks
            .entry(coord)
            .or_insert_with(|| Chunk::generate(coord, self.world_seed, map));
    }

    /// Ensures all chunks within Chebyshev `radius` of `center` are loaded.
    pub fn ensure_radius(&mut self, center: ChunkCoord, radius: i32) {
        let r = radius.max(0);
        for dz in -r..=r {
            for dx in -r..=r {
                self.ensure_chunk(ChunkCoord {
                    cx: center.cx + dx,
                    cz: center.cz + dz,
                });
            }
        }
    }

    /// Drops unmodified chunks outside Chebyshev `keep_radius` of every active center.
    pub fn unload_distant_chunks(&mut self, active_centers: &[ChunkCoord], keep_radius: i32) {
        let keep = keep_radius.max(1);
        self.chunks.retain(|&coord, chunk| {
            chunk.dirty
                || active_centers
                    .iter()
                    .any(|&center| coord.chebyshev_dist(center) <= keep)
        });
    }

    pub fn chunk_count(&self) -> usize {
        self.chunks.len()
    }

    pub fn chunk_blocks(&self, coord: ChunkCoord) -> Option<&[u8]> {
        self.chunks.get(&coord).map(|c| c.blocks.as_slice())
    }

    pub fn is_chunk_loaded(&self, coord: ChunkCoord) -> bool {
        self.chunks.contains_key(&coord)
    }

    /// Scans player-placed solid blocks across dirty chunks (`(Harbor, Shipyard, Town)` points).
    pub fn settlement_points(&self) -> (u16, u16, u16) {
        let mut harbor: u32 = 0;
        let mut shipyard: u32 = 0;
        let mut town: u32 = 0;
        for chunk in self.chunks.values() {
            if !chunk.dirty {
                continue;
            }
            for (byte_idx, &mask_byte) in chunk.placed.iter().enumerate() {
                if mask_byte == 0 {
                    continue;
                }
                for bit in 0..8usize {
                    if (mask_byte & (1u8 << bit)) == 0 {
                        continue;
                    }
                    let idx = byte_idx * 8 + bit;
                    let ly = (idx / (CHUNK_SIZE * CHUNK_SIZE)) as u8;
                    match BlockId(chunk.blocks[idx]) {
                        BlockId::PLANKS | BlockId::WOOD => {
                            if ly <= SEA_LEVEL + 3 {
                                harbor += 1;
                            } else {
                                town += 1;
                            }
                        }
                        BlockId::WORKBENCH => {
                            shipyard += 3;
                            town += 2;
                        }
                        BlockId::SAIL => {
                            shipyard += 2;
                        }
                        BlockId::CANNON => {
                            shipyard += 2;
                            town += 2;
                        }
                        BlockId::WALL | BlockId::THATCH => {
                            town += 1;
                        }
                        _ => {}
                    }
                }
            }
        }
        (
            harbor.min(u16::MAX as u32) as u16,
            shipyard.min(u16::MAX as u32) as u16,
            town.min(u16::MAX as u32) as u16,
        )
    }

    pub fn chunk_snapshot(&self, coord: ChunkCoord) -> Option<WorldMsg> {
        self.chunks.get(&coord).map(|c| c.to_snapshot_msg(coord))
    }

    pub fn remove_chunk(&mut self, coord: ChunkCoord) {
        self.chunks.remove(&coord);
    }

    pub fn get_block(&self, wx: i32, wy: i32, wz: i32) -> BlockId {
        let Some((coord, lx, ly, lz)) = world_to_chunk(wx, wy, wz) else {
            return BlockId::AIR;
        };
        self.chunks
            .get(&coord)
            .map_or(BlockId::AIR, |c| c.get(lx, ly, lz))
    }

    pub fn is_placed(&self, wx: i32, wy: i32, wz: i32) -> bool {
        let Some((coord, lx, ly, lz)) = world_to_chunk(wx, wy, wz) else {
            return false;
        };
        self.chunks
            .get(&coord)
            .is_some_and(|c| c.is_placed(lx, ly, lz))
    }

    pub fn is_within_bounds(&self, wx: i32, wy: i32, wz: i32) -> bool {
        let Some((coord, _, _, _)) = world_to_chunk(wx, wy, wz) else {
            return false;
        };
        self.chunks.contains_key(&coord)
    }

    pub fn set_block(
        &mut self,
        wx: i32,
        wy: i32,
        wz: i32,
        block: BlockId,
        placed: bool,
    ) -> Option<WorldMsg> {
        let (coord, lx, ly, lz) = world_to_chunk(wx, wy, wz)?;
        let chunk = self.chunks.get_mut(&coord)?;
        chunk.set(lx, ly, lz, block, placed);
        Some(WorldMsg::BlockDelta {
            wx,
            wy,
            wz,
            block: block.0,
            revision: chunk.revision,
        })
    }

    /// Returns snapshots for all loaded chunks (deterministic `BTreeMap` order).
    pub fn all_snapshots(&self) -> Vec<WorldMsg> {
        self.chunks
            .iter()
            .map(|(&coord, chunk)| chunk.to_snapshot_msg(coord))
            .collect()
    }

    /// Applies an incoming `WorldMsg` on a client mirror and returns the affected chunk if any.
    pub fn apply_msg(&mut self, msg: WorldMsg) -> Result<Option<ChunkCoord>, ChunkError> {
        match msg {
            WorldMsg::ChunkSnapshot {
                coord,
                revision,
                rle_blocks,
            } => {
                let blocks = decode_rle(&rle_blocks)?;
                self.chunks.insert(
                    coord,
                    Chunk {
                        blocks,
                        placed: vec![0u8; PLACED_BYTES],
                        revision,
                        dirty: false,
                    },
                );
                Ok(Some(coord))
            }
            WorldMsg::BlockDelta {
                wx,
                wy,
                wz,
                block,
                revision,
            } => {
                if let Some((coord, lx, ly, lz)) = world_to_chunk(wx, wy, wz)
                    && let Some(chunk) = self.chunks.get_mut(&coord)
                {
                    chunk.set(lx, ly, lz, BlockId(block), false);
                    chunk.revision = revision;
                    return Ok(Some(coord));
                }
                Ok(None)
            }
            WorldMsg::InventorySync { .. }
            | WorldMsg::ActionAck { .. }
            | WorldMsg::ChestSync { .. }
            | WorldMsg::ChestClosed { .. }
            | WorldMsg::ChestLid { .. }
            | WorldMsg::IslandState { .. } => Ok(None),
        }
    }

    /// Exports only chunks modified since world generation.
    pub fn dirty_chunks(&self) -> Vec<SavedChunk> {
        self.chunks
            .iter()
            .filter(|(_, c)| c.dirty)
            .map(|(&coord, c)| SavedChunk {
                coord,
                revision: c.revision,
                rle_blocks: encode_rle(&c.blocks),
                placed_bits: c.placed.clone(),
            })
            .collect()
    }

    pub fn load_saved_chunks(&mut self, saved: &[SavedChunk]) -> Result<(), ChunkError> {
        for sc in saved {
            let blocks = decode_rle(&sc.rle_blocks)?;
            if sc.placed_bits.len() != PLACED_BYTES {
                return Err(ChunkError::InvalidPlacedBits(sc.placed_bits.len()));
            }
            self.chunks.insert(
                sc.coord,
                Chunk {
                    blocks,
                    placed: sc.placed_bits.clone(),
                    revision: sc.revision,
                    dirty: true,
                },
            );
        }
        Ok(())
    }

    /// Surface spawn height `(y)` above the highest walkable ground block at `(wx, wz)`,
    /// avoiding tree canopies (`LEAVES` / `COCONUT`) and staying above `WATER`.
    pub fn surface_y(&self, wx: i32, wz: i32) -> f32 {
        for wy in (0..CHUNK_HEIGHT as i32).rev() {
            let blk = self.get_block(wx, wy, wz);
            if blk == BlockId::WATER {
                return (wy + 1) as f32;
            }
            if blk.is_solid() && blk != BlockId::LEAVES && blk != BlockId::COCONUT {
                return (wy + 1) as f32;
            }
        }
        1.0
    }

    /// Solid ground height `(y)` ignoring `WATER`, `LEAVES`, and `COCONUT` so terrestrial
    /// actors never treat lagoon or ocean water as walkable floor.
    pub fn ground_surface_y(&self, wx: i32, wz: i32) -> f32 {
        for wy in (0..CHUNK_HEIGHT as i32).rev() {
            let blk = self.get_block(wx, wy, wz);
            if blk.is_solid() && blk != BlockId::LEAVES && blk != BlockId::COCONUT {
                return (wy + 1) as f32;
            }
        }
        1.0
    }

    /// Valheim-style structural support check: returns `true` if a newly placed block
    /// at `(wx, wy, wz)` is within `max_support_distance` steps of a natural grounded block.
    pub fn has_structural_support(&self, wx: i32, wy: i32, wz: i32, max_dist: u8) -> bool {
        let max_d = max_dist as u32;
        if max_d == 0 {
            return false;
        }
        let mut visited = BTreeSet::new();
        let mut queue = VecDeque::new();
        visited.insert((wx, wy, wz));
        queue.push_back((wx, wy, wz, 0u32));

        while let Some((x, y, z, dist)) = queue.pop_front() {
            if dist >= max_d {
                continue;
            }
            for (dx, dy, dz) in NEIGHBORS_6 {
                let nx = x + dx;
                let ny = y + dy;
                let nz = z + dz;
                if !self.is_within_bounds(nx, ny, nz) || !visited.insert((nx, ny, nz)) {
                    continue;
                }
                let blk = self.get_block(nx, ny, nz);
                if !blk.is_solid() {
                    continue;
                }
                // Any natural (non-player-placed) solid block grounds the structure.
                if !self.is_placed(nx, ny, nz) {
                    return true;
                }
                queue.push_back((nx, ny, nz, dist + 1));
            }
        }
        false
    }

    /// After breaking a block at `origin`, collapses any player-placed blocks within
    /// `max_dist` that lost structural support from natural terrain (deterministic order).
    pub fn collapse_unsupported(&mut self, origin: (i32, i32, i32), max_dist: u8) -> Vec<WorldMsg> {
        let r = max_dist as i32;
        let (ox, oy, oz) = origin;
        let mut candidates = BTreeSet::new();
        for x in (ox - r)..=(ox + r) {
            for y in (oy - r).max(0)..=(oy + r).min(CHUNK_HEIGHT as i32 - 1) {
                for z in (oz - r)..=(oz + r) {
                    if self.is_placed(x, y, z) && self.get_block(x, y, z).is_solid() {
                        candidates.insert((x, y, z));
                    }
                }
            }
        }
        if candidates.is_empty() {
            return Vec::new();
        }

        // Multi-source BFS from every natural solid block adjacent to the candidate region.
        let mut dists: BTreeMap<(i32, i32, i32), u8> = BTreeMap::new();
        let mut queue: VecDeque<((i32, i32, i32), u8)> = VecDeque::new();
        let pad = r + 1;
        for x in (ox - pad)..=(ox + pad) {
            for y in (oy - pad).max(0)..=(oy + pad).min(CHUNK_HEIGHT as i32 - 1) {
                for z in (oz - pad)..=(oz + pad) {
                    if self.is_within_bounds(x, y, z)
                        && self.get_block(x, y, z).is_solid()
                        && !self.is_placed(x, y, z)
                    {
                        dists.insert((x, y, z), 0);
                        queue.push_back(((x, y, z), 0));
                    }
                }
            }
        }

        while let Some(((x, y, z), d)) = queue.pop_front() {
            if d >= max_dist {
                continue;
            }
            for (dx, dy, dz) in NEIGHBORS_6 {
                let np = (x + dx, y + dy, z + dz);
                if dists.contains_key(&np) {
                    continue;
                }
                if self.is_placed(np.0, np.1, np.2) && self.get_block(np.0, np.1, np.2).is_solid() {
                    dists.insert(np, d + 1);
                    queue.push_back((np, d + 1));
                }
            }
        }

        let mut deltas = Vec::new();
        for (x, y, z) in candidates {
            if !dists.contains_key(&(x, y, z))
                && let Some(delta) = self.set_block(x, y, z, BlockId::AIR, false)
            {
                deltas.push(delta);
            }
        }
        deltas
    }

    /// Deterministic state hash over all loaded chunks for replay verification.
    pub fn state_hash(&self) -> u64 {
        let mut h: u64 = 0xcbf29ce484222325;
        for (coord, chunk) in &self.chunks {
            for v in [coord.cx as u64, coord.cz as u64, chunk.revision] {
                h ^= v;
                h = h.wrapping_mul(0x100000001b3);
            }
            for &b in &chunk.blocks {
                h ^= u64::from(b);
                h = h.wrapping_mul(0x100000001b3);
            }
            for &p in &chunk.placed {
                h ^= u64::from(p);
                h = h.wrapping_mul(0x100000001b3);
            }
        }
        h
    }
}

/// Deterministic surface height `(y)` at `(wx, wz)` without loading or allocating chunks.
pub fn island_surface_y(wx: i32, wz: i32, seed: u64, map: &SurvivalMap) -> f32 {
    let (h, _) = island_column_info(wx, wz, seed, map);
    (h.max(SEA_LEVEL) + 1) as f32
}

/// Deterministic solid seafloor/terrain height `(y)` at `(wx, wz)` without clamping to `SEA_LEVEL`.
pub fn island_ground_y(wx: i32, wz: i32, seed: u64, map: &SurvivalMap) -> f32 {
    let (h, _) = island_column_info(wx, wz, seed, map);
    (h + 1) as f32
}

/// Pure integer island height + biome classifier driven by `map` preset thresholds.
pub fn island_column_info(wx: i32, wz: i32, seed: u64, map: &SurvivalMap) -> (u8, IslandBiome) {
    let c = &map.spawn_cove;
    if map.is_spawn_beach_cove(wx, wz) {
        return (SEA_LEVEL + 1, IslandBiome::Beach);
    }
    if wx >= c.x_min && wx <= c.x_max && wz == c.shore_z {
        return (SEA_LEVEL, IslandBiome::Beach);
    }
    if wx >= c.lagoon_edge_x_min && wx <= c.lagoon_edge_x_max && wz == c.lagoon_edge_z {
        return (SEA_LEVEL - 1, IslandBiome::Lagoon);
    }
    if let Some(w) = &map.wreck
        && map.is_wreck_footprint(wx, wz)
    {
        let h = if wx <= w.step1_max[0] && wz <= w.step1_max[1] {
            SEA_LEVEL + 1
        } else if wx <= w.step2_max[0] && wz <= w.step2_max[1] {
            SEA_LEVEL
        } else {
            SEA_LEVEL - 1
        };
        return (h, IslandBiome::Lagoon);
    }

    let isl = &map.island;
    let dx = (wx - isl.center[0]) as i64;
    let dz = (wz - isl.center[1]) as i64;
    let dist = ((dx * dx + dz * dz) as u64).isqrt() as i32;

    let coast_warp = (bilinear_noise(wx, wz, 16, seed ^ 0xA5A5_5A5A, isl.coast_warp_coarse) as i32
        - (isl.coast_warp_coarse / 2) as i32)
        + (bilinear_noise(wx, wz, 8, seed ^ 0x5A5A_A5A5, isl.coast_warp_fine) as i32
            - (isl.coast_warp_fine / 2) as i32);
    let eff_r = (dist + coast_warp).max(0);

    let hill_noise = bilinear_noise(wx, wz, 12, seed.wrapping_add(0x1357), 5) as i32;
    let detail = bilinear_noise(wx, wz, 4, seed.wrapping_add(0x9e37), 2) as i32;

    let (base_h, base_biome) = if eff_r <= isl.mountain_radius {
        // Central volcanic / limestone peak.
        let peak_rise =
            ((isl.mountain_radius - eff_r) * isl.mountain_peak_rise) / isl.mountain_radius;
        let ridge = bilinear_noise(wx, wz, 6, seed ^ 0xCAFE, 4) as i32;
        (
            (SEA_LEVEL as i32 + isl.mountain_base_offset + peak_rise + ridge).clamp(
                SEA_LEVEL as i32 + isl.mountain_base_offset,
                SEA_LEVEL as i32 + isl.mountain_max_offset,
            ) as u8,
            IslandBiome::Mountain,
        )
    } else if eff_r <= isl.jungle_radius {
        // Lush interior tropical jungle.
        let span = (isl.jungle_radius - isl.mountain_radius).max(1);
        let rise = ((isl.jungle_radius - eff_r) * isl.jungle_rise) / span;
        (
            (SEA_LEVEL as i32 + isl.jungle_base_offset + rise + hill_noise / 2 + detail).clamp(
                SEA_LEVEL as i32 + isl.jungle_base_offset,
                SEA_LEVEL as i32 + isl.jungle_max_offset,
            ) as u8,
            IslandBiome::Jungle,
        )
    } else if eff_r <= isl.palm_grove_radius {
        // Coastal coconut palm belt (`SEA_LEVEL + 2..=5`).
        let rise = (isl.palm_grove_radius - eff_r) / 6;
        (
            (SEA_LEVEL as i32 + 2 + rise + detail / 2)
                .clamp(SEA_LEVEL as i32 + 2, SEA_LEVEL as i32 + 5) as u8,
            IslandBiome::PalmGrove,
        )
    } else if eff_r <= isl.beach_radius {
        // Wide white-sand Caribbean beach (`SEA_LEVEL..=SEA_LEVEL + 2`).
        let h = if eff_r <= isl.beach_inner_radius {
            SEA_LEVEL + 1 + (detail as u8 / 2)
        } else {
            SEA_LEVEL
        };
        (h, IslandBiome::Beach)
    } else if eff_r <= isl.lagoon_radius {
        // Gently shelving turquoise lagoon (`SEA_LEVEL - 5..=SEA_LEVEL - 1`).
        let into_lagoon = eff_r - isl.beach_radius;
        let floor = match into_lagoon {
            1..=3 => SEA_LEVEL - 1,
            4..=6 => SEA_LEVEL - 2,
            7..=9 => SEA_LEVEL - 3,
            _ => SEA_LEVEL - 5,
        };
        (floor, IslandBiome::Lagoon)
    } else if eff_r <= isl.reef_radius {
        // Submerged barrier coral reef ring (`SEA_LEVEL - 4..=SEA_LEVEL - 2`).
        let reef_h = (SEA_LEVEL - 4) + (bilinear_noise(wx, wz, 4, seed ^ 0xBEEF, 2) as u8);
        (
            reef_h.clamp(SEA_LEVEL - 4, SEA_LEVEL - 2),
            IslandBiome::CoralReef,
        )
    } else {
        // Deep open Caribbean sea (`SEA_LEVEL - 9..=SEA_LEVEL - 5`).
        let floor = (SEA_LEVEL - 9) + (bilinear_noise(wx, wz, 16, seed ^ 0x7777, 4) as u8);
        (
            floor.clamp(SEA_LEVEL - 9, SEA_LEVEL - 5),
            IslandBiome::DeepOcean,
        )
    };

    if base_h >= SEA_LEVEL {
        let s_dist2 = map.stream_dist_sq(wx, wz);
        if s_dist2 <= map.stream.bed_radius_sq {
            let bed = base_h.saturating_sub(2).max(SEA_LEVEL - 1);
            return (bed, IslandBiome::Stream);
        }
        if s_dist2 <= map.stream.bank_radius_sq && base_h > SEA_LEVEL + 1 {
            return (base_h - 1, base_biome);
        }
    }

    (base_h, base_biome)
}

/// Grounded 18th-century brigantine shipwreck positioned from `map.wreck` with walkable
/// gangplank, broken masts, tattered sail, deck cannons, and salvage chests.
pub fn shipwreck_block_at(wx: i32, wy: i32, wz: i32, map: &SurvivalMap) -> Option<BlockId> {
    let w = map.wreck.as_ref()?;
    let rx = wx - w.origin[0];
    let ry = wy - w.origin[1];
    let rz = wz - w.origin[2];

    // Gangplank from beach onto stern deck.
    if (0..=1).contains(&rx) && (-1..=0).contains(&rz) && ry == 2 {
        return Some(BlockId::PLANKS);
    }
    if !(0..=16).contains(&rx) || !(0..=6).contains(&rz) || !(0..=11).contains(&ry) {
        return None;
    }

    // Salvage chests, stern lantern & deck cannons from preset coordinates.
    if w.chests.contains(&[wx, wy, wz]) {
        return Some(BlockId::CHEST);
    }
    if w.lantern == Some([wx, wy, wz]) {
        return Some(BlockId::TORCH);
    }
    if w.cannons.contains(&[wx, wy, wz]) {
        return Some(BlockId::CANNON);
    }
    // Broken mainmast + yardarm + tattered canvas sail + foremast stump + bowsprit.
    if (rx, rz) == (8, 3) && (3..=10).contains(&ry) {
        return Some(BlockId::WOOD);
    }
    if rx == 8 && (1..=5).contains(&rz) && ry == 8 {
        return Some(BlockId::WOOD);
    }
    if rx == 9 && (1..=5).contains(&rz) && (5..=7).contains(&ry) && !(rz == 4 && ry == 5) {
        return Some(BlockId::SAIL);
    }
    if (rx, rz) == (13, 3) && (3..=7).contains(&ry) {
        return Some(BlockId::WOOD);
    }
    if (15..=16).contains(&rx) && rz == 3 && ry == 3 {
        return Some(BlockId::WOOD);
    }

    let half_beam = match rx {
        0..=2 => 2,
        3..=11 => 3,
        12..=14 => 2,
        15 => 1,
        _ => 0,
    };
    let dz = (rz - 3).abs();
    if dz > half_beam {
        return None;
    }

    // Jagged reef hull breach on starboard midships for authentic shipwreck silhouette.
    if (9..=10).contains(&rx) && rz == 6 && ry >= 2 {
        return None;
    }

    match ry {
        0 => {
            if dz <= half_beam.saturating_sub(1) {
                Some(BlockId::WOOD)
            } else {
                None
            }
        }
        1 => {
            if dz == half_beam || rx == 0 || rx == 15 {
                Some(BlockId::WOOD)
            } else {
                Some(BlockId::PLANKS)
            }
        }
        2 => Some(BlockId::PLANKS),
        3 => {
            if rx <= 3 {
                Some(BlockId::PLANKS)
            } else if dz == half_beam && !(rx == 1 && rz <= 1) {
                Some(BlockId::WOOD)
            } else {
                None
            }
        }
        4 if rx <= 2 && (dz == half_beam || rx == 0) => Some(BlockId::WOOD),
        _ => None,
    }
}

/// Seamless world-coordinate coconut palms (`COCONUT` clusters under drooping fronds) and
/// interior jungle canopy trees evaluated across the `3x3` neighborhood of `8x8` tree cells.
fn tree_block_at(wx: i32, wy: i32, wz: i32, seed: u64, map: &SurvivalMap) -> Option<BlockId> {
    let cell_x = wx.div_euclid(8);
    let cell_z = wz.div_euclid(8);
    for gz in (cell_z - 1)..=(cell_z + 1) {
        for gx in (cell_x - 1)..=(cell_x + 1) {
            let h_cell = hash_coords(gx, 77, gz, seed);
            if h_cell.is_multiple_of(3) {
                continue;
            }
            let tx = gx * 8 + 2 + ((h_cell >> 8) % 4) as i32;
            let tz = gz * 8 + 2 + ((h_cell >> 16) % 4) as i32;
            if map.is_spawn_beach_cove(tx, tz)
                || map.is_wreck_footprint(tx, tz)
                || map.is_spawn_tree_clear(tx, tz)
                || map.stream_dist_sq(tx, tz) <= map.stream.clearance_radius_sq
            {
                continue;
            }
            let (th_u8, biome) = island_column_info(tx, tz, seed, map);
            let th = th_u8 as i32;
            if th <= SEA_LEVEL as i32 {
                continue;
            }
            match biome {
                IslandBiome::Beach | IslandBiome::PalmGrove => {
                    let trunk_h = 5 + ((h_cell >> 24) % 2) as i32;
                    let top_y = th + trunk_h;
                    let dx = wx - tx;
                    let dz = wz - tz;
                    if dx == 0 && dz == 0 && wy > th && wy <= top_y {
                        return Some(BlockId::WOOD);
                    }
                    if dx == 0 && dz == 0 && wy == top_y + 1 {
                        return Some(BlockId::LEAVES);
                    }
                    // Coconut clusters tucked directly beneath the palm crown.
                    if wy == top_y - 1
                        && ((dx.abs() == 1 && dz == 0) || (dx == 0 && dz.abs() == 1))
                        && ((h_cell >> (28 + (dx + dz + 2) as u32)) & 1) == 0
                    {
                        return Some(BlockId::COCONUT);
                    }
                    // Drooping 4-way & diagonal palm fronds.
                    if wy == top_y
                        && ((dx.abs() <= 2 && dz == 0)
                            || (dz.abs() <= 2 && dx == 0)
                            || (dx.abs() == 1 && dz.abs() == 1))
                        && (dx != 0 || dz != 0)
                    {
                        return Some(BlockId::LEAVES);
                    }
                    if wy == top_y - 1 && ((dx.abs() == 2 && dz == 0) || (dz.abs() == 2 && dx == 0))
                    {
                        return Some(BlockId::LEAVES);
                    }
                }
                IslandBiome::Jungle => {
                    let trunk_h = 6 + ((h_cell >> 24) % 3) as i32;
                    let top_y = th + trunk_h;
                    let dx = wx - tx;
                    let dz = wz - tz;
                    if dx == 0 && dz == 0 && wy > th && wy <= top_y {
                        return Some(BlockId::WOOD);
                    }
                    if (top_y - 1..=top_y).contains(&wy)
                        && dx.abs() <= 2
                        && dz.abs() <= 2
                        && (dx.abs() + dz.abs() <= 3)
                    {
                        return Some(BlockId::LEAVES);
                    }
                    if wy == top_y + 1 && dx.abs() <= 1 && dz.abs() <= 1 {
                        return Some(BlockId::LEAVES);
                    }
                }
                _ => {}
            }
        }
    }
    None
}

#[allow(clippy::too_many_arguments)]
fn is_cave_air(
    wx: i32,
    ly: u8,
    wz: i32,
    h: u8,
    min_neighbor_h: u8,
    biome: IslandBiome,
    seed: u64,
    map: &SurvivalMap,
) -> bool {
    // Keep bedrock (`y=0`) and stone floor (`y=1`) intact, and never carve the top surface block
    // (`ly == h`) so `ground_surface_y` always matches unloaded `island_ground_y`.
    if ly <= 1 || ly >= h {
        return false;
    }
    let is_water_biome = matches!(
        biome,
        IslandBiome::DeepOcean | IslandBiome::CoralReef | IslandBiome::Lagoon | IslandBiome::Stream
    );
    if is_water_biome || h <= SEA_LEVEL {
        if ly > h.saturating_sub(4) {
            return false;
        }
    } else if ly > h.saturating_sub(2) {
        // Allow horizontal cave mouths on steep Mountain/Jungle hillsides above sea level.
        let steep_hillside = matches!(biome, IslandBiome::Mountain | IslandBiome::Jungle)
            && ly > SEA_LEVEL + 1
            && min_neighbor_h < ly;
        if !steep_hillside {
            return false;
        }
    }
    // Never let underwater-level caves open sideways into the ocean or lagoon.
    if ly <= SEA_LEVEL && min_neighbor_h < ly {
        return false;
    }
    // Keep spawn beach cove and shipwreck footprint solid near the surface.
    if ly >= SEA_LEVEL.saturating_sub(4)
        && (map.is_spawn_beach_cove(wx, wz) || map.is_wreck_footprint(wx, wz))
    {
        return false;
    }

    let wy = ly as i32;
    let n1 = trilinear_noise(wx, wy * 2, wz, 10, seed ^ 0xC4FE_1111, 1000);
    let n2 = trilinear_noise(wx, wy * 2, wz, 10, seed ^ 0xC4FE_2222, 1000);
    let tunnel = n1.abs_diff(500) < 120 && n2.abs_diff(500) < 120;
    let cavern = ly <= SEA_LEVEL.saturating_sub(10)
        && trilinear_noise(wx, wy * 2, wz, 14, seed ^ 0xC4FE_3333, 1000) > 745;
    tunnel || cavern
}

fn trilinear_noise(wx: i32, wy: i32, wz: i32, step: i32, seed: u64, amplitude: u64) -> u64 {
    let gx = wx.div_euclid(step);
    let gy = wy.div_euclid(step);
    let gz = wz.div_euclid(step);
    let fx = wx.rem_euclid(step) as u64;
    let fy = wy.rem_euclid(step) as u64;
    let fz = wz.rem_euclid(step) as u64;
    let s = step as u64;

    let sample = |x, y, z| hash_coords(x, y, z, seed) % (amplitude + 1);
    let c000 = sample(gx, gy, gz);
    let c100 = sample(gx + 1, gy, gz);
    let c010 = sample(gx, gy + 1, gz);
    let c110 = sample(gx + 1, gy + 1, gz);
    let c001 = sample(gx, gy, gz + 1);
    let c101 = sample(gx + 1, gy, gz + 1);
    let c011 = sample(gx, gy + 1, gz + 1);
    let c111 = sample(gx + 1, gy + 1, gz + 1);

    let c00 = c000 * (s - fx) + c100 * fx;
    let c10 = c010 * (s - fx) + c110 * fx;
    let c01 = c001 * (s - fx) + c101 * fx;
    let c11 = c011 * (s - fx) + c111 * fx;

    let c0 = (c00 * (s - fy) + c10 * fy) / s;
    let c1 = (c01 * (s - fy) + c11 * fy) / s;
    (c0 * (s - fz) + c1 * fz) / (s * s)
}

fn bilinear_noise(wx: i32, wz: i32, step: i32, seed: u64, amplitude: u64) -> u64 {
    let gx = wx.div_euclid(step);
    let gz = wz.div_euclid(step);
    let fx = wx.rem_euclid(step) as u64;
    let fz = wz.rem_euclid(step) as u64;
    let s = step as u64;

    let v00 = hash_coords(gx, 0, gz, seed) % (amplitude + 1);
    let v10 = hash_coords(gx + 1, 0, gz, seed) % (amplitude + 1);
    let v01 = hash_coords(gx, 0, gz + 1, seed) % (amplitude + 1);
    let v11 = hash_coords(gx + 1, 0, gz + 1, seed) % (amplitude + 1);

    let top = v00 * (s - fx) + v10 * fx;
    let bot = v01 * (s - fx) + v11 * fx;
    (top * (s - fz) + bot * fz) / (s * s)
}

fn hash_coords(x: i32, y: i32, z: i32, seed: u64) -> u64 {
    let mut v = seed
        .wrapping_add((x as i64 as u64).wrapping_mul(0x9e3779b97f4a7c15))
        .wrapping_add((y as i64 as u64).wrapping_mul(0xbf58476d1ce4e5b9))
        .wrapping_add((z as i64 as u64).wrapping_mul(0x94d049bb133111eb));
    v ^= v >> 30;
    v = v.wrapping_mul(0xbf58476d1ce4e5b9);
    v ^= v >> 27;
    v = v.wrapping_mul(0x94d049bb133111eb);
    v ^ (v >> 31)
}
