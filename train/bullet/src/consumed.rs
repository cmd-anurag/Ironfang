//! `ironfang-train consumed`: which chunks a run trained on, so a later run can leave them out.
//!
//! The loader's chunk order is a pure function of the chunk index, the seed and the resume point
//! (`binpack::ChunkOrder`, `binpack::resume_seed`), so it can be replayed without the GPU. Each
//! segment of a run (its fresh start, or a resume) is given as SKIP:POSITIONS: SKIP is what bullet
//! passes on that start (batch size x batches already done, 0 for a fresh start), POSITIONS the
//! positions the segment trained on.
//!
//! A segment fills shuffle buffers from the chunk stream group by group (the chunks of one group
//! are converted in parallel, so their positions interleave), and trains on whole buffers in order
//! except the last, which is shuffled and partly used. So every chunk of every group up to the one
//! in which the stream reaches ceil(POSITIONS / buffer) buffers may have been trained on. The
//! filter's random keep rules make the real position count per chunk differ from its expectation;
//! over a whole segment the difference is a few hundred thousand positions at most (about one
//! chunk), and `--margin-groups` extra groups cover it.
//!
//! Expected kept positions per chunk (sum of keep probabilities under the filter) are computed once
//! over every chunk of the files and cached in `--counts`.

use std::{
    collections::{HashMap, HashSet},
    fs::File,
    io::Write,
    sync::atomic::{AtomicUsize, Ordering},
    thread,
};

use crate::{
    binpack::{self, ChunkKey, ChunkLoc, ChunkOrder},
    data::Filter,
};

pub struct Args {
    pub data: Vec<String>,
    /// Chunk list the replayed run excluded (its `--exclude`); also copied into the output.
    pub exclude: Option<String>,
    pub seed: u64,
    /// The replayed run's `--threads` (sets the group size).
    pub threads: usize,
    pub buffer_mb: usize,
    /// (skip, positions) per segment.
    pub segments: Vec<(usize, usize)>,
    pub margin_groups: usize,
    pub count_threads: usize,
    pub counts: Option<String>,
    pub out: String,
    pub filter: Filter,
}

#[derive(Clone, Copy, Default)]
struct Count {
    raw: u64,
    expected: f64,
}

fn count_chunks(paths: &[String], chunks: &[ChunkLoc], threads: usize, filter: &Filter) -> Vec<Count> {
    let mut out = vec![Count::default(); chunks.len()];
    let done = AtomicUsize::new(0);
    let per = chunks.len().div_ceil(threads.max(1));
    let start = std::time::Instant::now();
    thread::scope(|s| {
        for (part, slots) in chunks.chunks(per).zip(out.chunks_mut(per)) {
            let done = &done;
            s.spawn(move || {
                let mut files: Vec<File> = paths.iter().map(|p| File::open(p).unwrap()).collect();
                let mut buf = Vec::new();
                for (c, slot) in part.iter().zip(slots.iter_mut()) {
                    binpack::read_chunk(&mut files, c, &mut buf);
                    binpack::for_each_entry(&buf, |e| {
                        slot.raw += 1;
                        slot.expected += filter.keep_chance(e);
                    });
                    let n = done.fetch_add(1, Ordering::Relaxed) + 1;
                    if n % 2000 == 0 {
                        let t = start.elapsed().as_secs_f64();
                        println!("counted {n} / {} chunks, {t:.0} s", chunks.len());
                    }
                }
            });
        }
    });
    out
}

fn filter_tag(filter: &Filter) -> String {
    format!("{filter:?}").split_whitespace().collect::<Vec<_>>().join(" ")
}

/// Per-chunk counts for `chunks`, from the cache if it holds this filter and every chunk.
fn counts(args: &Args, chunks: &[ChunkLoc]) -> Vec<Count> {
    let tag = format!("# filter {}", filter_tag(&args.filter));
    if let Some(path) = &args.counts
        && let Ok(text) = std::fs::read_to_string(path)
    {
        let mut lines = text.lines();
        if lines.next() == Some(tag.as_str()) {
            let cached: HashMap<ChunkKey, Count> = lines
                .map(|l| {
                    let f: Vec<&str> = l.split('\t').collect();
                    let c = Count { raw: f[2].parse().unwrap(), expected: f[3].parse().unwrap() };
                    ((f[0].to_string(), f[1].parse().unwrap()), c)
                })
                .collect();
            let found: Option<Vec<Count>> =
                chunks.iter().map(|c| cached.get(&binpack::chunk_key(&args.data, c)).copied()).collect();
            if let Some(found) = found {
                println!("chunk counts from {path}");
                return found;
            }
        }
        println!("{path}: other filter or chunks, counting again");
    }
    let found = count_chunks(&args.data, chunks, args.count_threads, &args.filter);
    if let Some(path) = &args.counts {
        let mut f = std::io::BufWriter::new(File::create(path).unwrap());
        writeln!(f, "{tag}").unwrap();
        for (c, n) in chunks.iter().zip(&found) {
            let (name, off) = binpack::chunk_key(&args.data, c);
            writeln!(f, "{name}\t{off}\t{}\t{:.3}", n.raw, n.expected).unwrap();
        }
        println!("wrote {path}");
    }
    found
}

/// Indices (into the run's chunk index) of the chunks one segment may have trained on.
fn replay(expected: &[f64], seed: u64, skip: usize, positions: usize, group: usize, buffer: usize, margin: usize) -> (Vec<usize>, f64, u64) {
    let total: f64 = expected.iter().sum();
    assert!(total > 0.0, "no usable positions in the index");
    let target = (positions.div_ceil(buffer) * buffer) as f64;
    let mut order = ChunkOrder::new(expected.len(), binpack::resume_seed(seed, skip));
    let (mut marked, mut cum, mut extra, mut passes) = (Vec::new(), 0.0, 0, 0);
    'outer: loop {
        passes += 1;
        for g in order.next_pass().chunks(group) {
            if cum >= target {
                if extra == margin {
                    break 'outer;
                }
                extra += 1;
            }
            for &i in g {
                marked.push(i);
                cum += expected[i];
            }
        }
    }
    (marked, cum, passes)
}

pub fn run(args: Args) {
    assert!(!args.data.is_empty(), "no --data given");
    assert!(!args.segments.is_empty(), "no --segment given");
    let all = binpack::index_files(&args.data);
    let all_counts = counts(&args, &all);
    let by_key: HashMap<ChunkKey, Count> =
        all.iter().zip(&all_counts).map(|(c, n)| (binpack::chunk_key(&args.data, c), *n)).collect();
    let sum = |keys: &mut dyn Iterator<Item = &ChunkKey>| {
        keys.fold(Count::default(), |a, k| {
            let n = by_key[k];
            Count { raw: a.raw + n.raw, expected: a.expected + n.expected }
        })
    };
    let all_keys: Vec<ChunkKey> = all.iter().map(|c| binpack::chunk_key(&args.data, c)).collect();
    let t = sum(&mut all_keys.iter());
    println!("all files: {} chunks, {:.3}B positions, {:.3}B usable (expected)", all.len(), t.raw as f64 / 1e9, t.expected / 1e9);

    // The replayed run's index: all chunks minus its exclude list, in the same order as the loader.
    let excluded: HashSet<ChunkKey> = args.exclude.as_deref().map(binpack::read_chunk_list).unwrap_or_default();
    let index: Vec<&ChunkKey> = all_keys.iter().filter(|k| !excluded.contains(*k)).collect();
    let expected: Vec<f64> = index.iter().map(|k| by_key[*k].expected).collect();
    if !excluded.is_empty() {
        println!("run index: {} chunks ({} excluded), {:.3}B usable", index.len(), all.len() - index.len(), expected.iter().sum::<f64>() / 1e9);
    }

    let group = args.threads.max(1) * binpack::GROUP_PER_THREAD;
    let buffer = binpack::buffer_positions(args.buffer_mb);
    let mut union: HashSet<usize> = HashSet::new();
    let mut seen_by: Vec<u8> = vec![0; index.len()];
    for (s, &(skip, positions)) in args.segments.iter().enumerate() {
        let (marked, cum, passes) = replay(&expected, args.seed, skip, positions, group, buffer, args.margin_groups);
        println!(
            "segment {}: skip {skip}, {:.4}B positions trained -> {} chunks, {:.4}B usable in them, {passes} pass(es)",
            s + 1,
            positions as f64 / 1e9,
            marked.len(),
            cum / 1e9
        );
        if passes > 1 {
            println!("  note: the segment wrapped around its index, so it repeated chunks");
        }
        for &i in &marked {
            seen_by[i] += 1;
            union.insert(i);
        }
    }
    let twice = seen_by.iter().filter(|&&n| n > 1).count();
    let consumed: Vec<&ChunkKey> = union.iter().map(|&i| index[i]).collect();
    let c = sum(&mut consumed.iter().copied());
    println!(
        "consumed: {} chunks ({} by more than one segment), {:.3}B usable",
        consumed.len(),
        twice,
        c.expected / 1e9
    );
    let left: Vec<&ChunkKey> = (0..index.len()).filter(|i| !union.contains(i)).map(|i| index[i]).collect();
    let l = sum(&mut left.iter().copied());
    println!("unseen:   {} chunks, {:.3}B positions, {:.3}B usable (expected)", left.len(), l.raw as f64 / 1e9, l.expected / 1e9);
    for (i, p) in args.data.iter().enumerate() {
        let name = binpack::file_name(p);
        let n: Vec<&ChunkKey> = left.iter().copied().filter(|k| k.0 == name).collect();
        let s = sum(&mut n.iter().copied());
        println!("  file {i} {name}: {} chunks, {:.3}B usable", n.len(), s.expected / 1e9);
    }

    let mut out: Vec<&ChunkKey> = consumed.iter().copied().chain(excluded.iter()).collect();
    out.sort();
    out.dedup();
    let mut f = std::io::BufWriter::new(File::create(&args.out).unwrap_or_else(|e| panic!("{}: {e}", args.out)));
    writeln!(f, "# chunks to exclude: ironfang-train consumed, seed {}, threads {}, buffer-mb {}", args.seed, args.threads, args.buffer_mb).unwrap();
    for (skip, positions) in &args.segments {
        writeln!(f, "# segment skip {skip} positions {positions}").unwrap();
    }
    if let Some(e) = &args.exclude {
        writeln!(f, "# plus every chunk of {e}").unwrap();
    }
    writeln!(f, "# filter {}", filter_tag(&args.filter)).unwrap();
    for (name, off) in &out {
        writeln!(f, "{name}\t{off}").unwrap();
    }
    println!("wrote {} ({} chunks)", args.out, out.len());
}
