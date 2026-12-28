//! Binpack chunk index and a loader that visits the chunks of all files in a random order.
//!
//! bullet's `SfBinpackLoader` reads the files one after another from the start, so a run shorter
//! than the dataset only ever sees the head of the first file. Here every chunk (~1 MB, a few
//! hundred games) of every file is indexed once, and each pass over the data reads them in a
//! fresh seeded permutation, so any prefix of the stream is a uniform sample of the whole set.
//!
//! The order is a pure function of the chunk index, the seed and the resume point (`ChunkOrder`,
//! `resume_seed`), so `ironfang-train consumed` can replay which chunks a run trained on, and
//! `--exclude` drops those chunks from the index of a later run.

use std::{
    collections::HashSet,
    fs::File,
    io::{BufReader, Read, Seek, SeekFrom},
    sync::{Arc, mpsc},
    thread,
};

use bullet_lib::game::formats::bulletformat::ChessBoard;
use bullet_trainer::reader::DataReader;
use rand::{SeedableRng, rngs::StdRng, seq::SliceRandom};
use sfbinpack::{
    ChunkReader, TrainingDataEntry,
    chess::{color::Color, piecetype::PieceType},
};

#[derive(Clone, Copy, Debug)]
pub struct ChunkLoc {
    pub file: u32,
    /// Offset of the chunk payload (after the 8-byte header).
    pub offset: u64,
    pub size: u32,
}

/// Walks the chunk headers ("BINP" + u32 size) of a binpack.
pub fn index_file(path: &str, file: u32) -> Vec<ChunkLoc> {
    let mut f = BufReader::new(File::open(path).unwrap_or_else(|e| panic!("{path}: {e}")));
    let len = f.get_ref().metadata().unwrap().len();
    let mut chunks = Vec::new();
    let mut off = 0u64;
    while off + 8 <= len {
        f.seek(SeekFrom::Start(off)).unwrap();
        let mut header = [0u8; 8];
        f.read_exact(&mut header).unwrap();
        assert_eq!(&header[..4], b"BINP", "{path}: bad chunk header at offset {off}");
        let size = u32::from_le_bytes(header[4..].try_into().unwrap());
        assert!(off + 8 + u64::from(size) <= len, "{path}: truncated chunk at offset {off}");
        chunks.push(ChunkLoc { file, offset: off + 8, size });
        off += 8 + u64::from(size);
    }
    chunks
}

pub fn index_files(paths: &[String]) -> Vec<ChunkLoc> {
    let mut all = Vec::new();
    for (i, p) in paths.iter().enumerate() {
        let chunks = index_file(p, i as u32);
        let bytes: u64 = chunks.iter().map(|c| u64::from(c.size)).sum();
        println!("{p}: {} chunks, {:.2} GB", chunks.len(), bytes as f64 / 1e9);
        all.extend(chunks);
    }
    all
}

/// File name without its directory: chunk keys stay valid when the data moves.
pub fn file_name(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

/// A chunk's identity across runs: (file name, payload offset).
pub type ChunkKey = (String, u64);

pub fn chunk_key(paths: &[String], c: &ChunkLoc) -> ChunkKey {
    (file_name(&paths[c.file as usize]).to_string(), c.offset)
}

/// Reads an exclude list: one chunk per line, `<file name>\t<payload offset>[\t...]`; `#` lines skipped.
pub fn read_chunk_list(path: &str) -> HashSet<ChunkKey> {
    let text = std::fs::read_to_string(path).unwrap_or_else(|e| panic!("{path}: {e}"));
    text.lines()
        .filter(|l| !l.is_empty() && !l.starts_with('#'))
        .map(|l| {
            let mut f = l.split('\t');
            let (Some(name), Some(off)) = (f.next(), f.next()) else { panic!("{path}: bad line {l}") };
            (name.to_string(), off.parse().unwrap_or_else(|_| panic!("{path}: bad offset in {l}")))
        })
        .collect()
}

/// The chunk index of a run: every chunk of `paths` (in order) except those in the exclude list.
pub fn index_files_excluding(paths: &[String], exclude: Option<&str>) -> Vec<ChunkLoc> {
    let all = index_files(paths);
    let Some(list) = exclude else { return all };
    let skip = read_chunk_list(list);
    let total = all.len();
    let kept: Vec<ChunkLoc> = all.into_iter().filter(|c| !skip.contains(&chunk_key(paths, c))).collect();
    println!("excluded {} of {total} chunks listed in {list} ({} remain)", total - kept.len(), kept.len());
    kept
}

/// Chunks read per group: the converter decodes `threads * GROUP_PER_THREAD` chunks at a time.
pub const GROUP_PER_THREAD: usize = 2;

/// Shuffle-buffer size in positions for `--buffer-mb`.
pub fn buffer_positions(buffer_mb: usize) -> usize {
    buffer_mb * 1024 * 1024 / std::mem::size_of::<ChessBoard>()
}

/// Seed of the chunk order of a run resumed after `skip_count` positions (bullet passes
/// batch size x batches done); a resumed run starts a different permutation instead of
/// replaying the first chunks.
pub fn resume_seed(seed: u64, skip_count: usize) -> u64 {
    seed ^ (skip_count as u64).wrapping_mul(0x9E37_79B9_7F4A_7C15)
}

/// Chunk visiting order over an index of `n` chunks: pass `e` reshuffles the order of pass `e - 1`
/// with seed `seed + e` (pass 0 shuffles 0..n).
pub struct ChunkOrder {
    order: Vec<usize>,
    seed: u64,
    epoch: u64,
}

impl ChunkOrder {
    pub fn new(n: usize, seed: u64) -> Self {
        Self { order: (0..n).collect(), seed, epoch: 0 }
    }

    /// The order of the next pass.
    pub fn next_pass(&mut self) -> &[usize] {
        self.order.shuffle(&mut StdRng::seed_from_u64(self.seed.wrapping_add(self.epoch)));
        self.epoch += 1;
        &self.order
    }
}

pub fn read_chunk(files: &mut [File], c: &ChunkLoc, buf: &mut Vec<u8>) {
    let f = &mut files[c.file as usize];
    buf.resize(c.size as usize, 0);
    f.seek(SeekFrom::Start(c.offset)).unwrap();
    f.read_exact(buf).unwrap();
}

pub fn for_each_entry(chunk: &[u8], mut f: impl FnMut(&TrainingDataEntry)) {
    let mut reader = ChunkReader::default();
    while reader.has_next(chunk) {
        f(&reader.next(chunk));
    }
}

/// Taken from bullet's `SfBinpackLoader` (Jamie Whiting, MIT licence, see NOTICE).
pub fn to_bulletformat(entry: &TrainingDataEntry) -> ChessBoard {
    let mut bbs = [0; 8];
    let stm = usize::from(entry.pos.side_to_move().ordinal());
    let pc_bb =
        |pt| entry.pos.pieces_bb_color(Color::Black, pt).bits() | entry.pos.pieces_bb_color(Color::White, pt).bits();
    bbs[0] = entry.pos.pieces_bb(Color::White).bits();
    bbs[1] = entry.pos.pieces_bb(Color::Black).bits();
    bbs[2] = pc_bb(PieceType::Pawn);
    bbs[3] = pc_bb(PieceType::Knight);
    bbs[4] = pc_bb(PieceType::Bishop);
    bbs[5] = pc_bb(PieceType::Rook);
    bbs[6] = pc_bb(PieceType::Queen);
    bbs[7] = pc_bb(PieceType::King);

    let mut score = entry.score;
    let mut result = f32::from(1 + entry.result) / 2.0;
    if stm > 0 {
        score = -score;
        result = 1.0 - result;
    }
    ChessBoard::from_raw(bbs, stm, score, result).expect("malformed binpack entry")
}

#[derive(Clone)]
pub struct ShuffledLoader<F> {
    paths: Arc<Vec<String>>,
    chunks: Arc<Vec<ChunkLoc>>,
    /// Positions per shuffle buffer.
    buffer_size: usize,
    threads: usize,
    seed: u64,
    filter: F,
}

impl<F> ShuffledLoader<F> {
    pub fn new(paths: &[String], exclude: Option<&str>, buffer_mb: usize, threads: usize, seed: u64, filter: F) -> Self {
        let chunks = index_files_excluding(paths, exclude);
        assert!(!chunks.is_empty(), "no data");
        Self {
            paths: Arc::new(paths.to_vec()),
            chunks: Arc::new(chunks),
            buffer_size: buffer_positions(buffer_mb),
            threads: threads.max(1),
            seed,
            filter,
        }
    }
}

impl<F> DataReader<ChessBoard> for ShuffledLoader<F>
where
    F: Fn(&TrainingDataEntry) -> bool + Clone + Send + Sync + 'static,
{
    /// Stops when `f` returns true; every thread exits once its downstream receiver is dropped.
    fn read_chunks<G: FnMut(&[ChessBoard]) -> bool>(&self, skip_count: usize, mut f: G) {
        let threads = self.threads;
        let buffer_size = self.buffer_size;
        let seed = resume_seed(self.seed, skip_count);

        let (raw_tx, raw_rx) = mpsc::sync_channel::<Vec<Vec<u8>>>(4);
        let paths = self.paths.clone();
        let chunks = self.chunks.clone();
        thread::spawn(move || {
            let mut files: Vec<File> = paths.iter().map(|p| File::open(p).unwrap()).collect();
            let mut order = ChunkOrder::new(chunks.len(), seed);
            loop {
                for group in order.next_pass().chunks(threads * GROUP_PER_THREAD) {
                    let raw = group
                        .iter()
                        .map(|&i| {
                            let mut buf = Vec::new();
                            read_chunk(&mut files, &chunks[i], &mut buf);
                            buf
                        })
                        .collect();
                    if raw_tx.send(raw).is_err() {
                        return;
                    }
                }
            }
        });

        let (conv_tx, conv_rx) = mpsc::sync_channel::<Vec<ChessBoard>>(4 * threads);
        let filter = self.filter.clone();
        thread::spawn(move || {
            while let Ok(raw) = raw_rx.recv() {
                let stop = thread::scope(|s| {
                    let handles: Vec<_> = raw
                        .iter()
                        .map(|chunk| {
                            let tx = conv_tx.clone();
                            let filter = &filter;
                            s.spawn(move || {
                                let mut out = Vec::new();
                                for_each_entry(chunk, |e| {
                                    if filter(e) {
                                        out.push(to_bulletformat(e));
                                    }
                                });
                                tx.send(out).is_err()
                            })
                        })
                        .collect();
                    handles.into_iter().any(|h| h.join().unwrap())
                });
                if stop {
                    return;
                }
            }
        });

        let (buf_tx, buf_rx) = mpsc::sync_channel::<Vec<ChessBoard>>(0);
        let shuffle_seed = seed ^ 0x5DEE_CE66_D1CE_5EED;
        thread::spawn(move || {
            let mut rng = StdRng::seed_from_u64(shuffle_seed);
            let mut buffer = Vec::with_capacity(buffer_size);
            while let Ok(converted) = conv_rx.recv() {
                for entry in converted {
                    buffer.push(entry);
                    if buffer.len() == buffer_size {
                        buffer.shuffle(&mut rng);
                        if buf_tx.send(std::mem::replace(&mut buffer, Vec::with_capacity(buffer_size))).is_err() {
                            return;
                        }
                    }
                }
            }
        });

        while let Ok(buffer) = buf_rx.recv() {
            if f(&buffer) {
                break;
            }
        }
    }
}
