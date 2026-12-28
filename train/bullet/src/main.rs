//! Ironfang K32H3 NNUE trainer (bullet).
//!
//!   ironfang-train parity [--engine build/ironfang] [--fens tests/data/puzzles.csv | --no-fens] [--random 400]
//!                         [--seed N] [--out DIR]
//!   ironfang-train train --data a.binpack [--data b.binpack ...] [--exclude CHUNKS] [--out DIR] [--name NAME]
//!                        [--superbatches N] [--batch-size N] [--batches-per-sb N] [--lr F] [--final-lr F]
//!                        [--warmup N] [--wdl-start F] [--wdl-end F] [--save-rate N] [--threads N]
//!                        [--buffer-mb N] [--seed N] [FILTER FLAGS] [--resume CHECKPOINT_DIR --start-sb N]
//!   FILTER FLAGS: [--min-ply N] [--early-ply N] [--wdl-filter off|prob|relative]
//!                 [--wdl-model a3,a2,a1,a0,b3,b2,b1,b0] [--random-skip F]
//!   ironfang-train export <checkpoint dir> <out.nnue>
//!   ironfang-train consumed --data a.binpack [--data ...] --segment SKIP:POSITIONS [--segment ...]
//!                           --out CHUNKS [--exclude CHUNKS] [--seed N] [--threads N] [--buffer-mb N]
//!                           [--margin-groups N] [--count-threads N] [--counts FILE] [FILTER FLAGS]
//!     (replays a run's chunk order; --data in the run's order and the run's seed, threads,
//!      buffer and filter; writes the chunks it may have trained on, for train --exclude)
//!
//! Run from the repository root (default paths are relative to it).

mod arch;
mod binpack;
mod coalesce;
mod consumed;
mod data;
mod export;
mod parity;
mod train;

use std::collections::VecDeque;

fn usage() -> ! {
    let doc = include_str!("main.rs").lines().skip(2).take_while(|l| l.starts_with("//!"));
    for line in doc {
        eprintln!("{}", line.trim_start_matches("//!").trim_start_matches(' '));
    }
    std::process::exit(2);
}

struct Opts(VecDeque<String>);

impl Opts {
    /// Parses a filter flag; returns false if `flag` is not one.
    fn filter_flag(&mut self, flag: &str, f: &mut data::Filter) -> bool {
        match flag {
            "--min-ply" => f.min_ply = self.value(flag),
            "--early-ply" => f.early_ply = self.value(flag),
            "--wdl-filter" => f.wdl_mode = self.value(flag),
            "--random-skip" => f.random_skip = self.value(flag),
            "--wdl-model" => {
                let v: String = self.value(flag);
                let c: Vec<f64> = v.split(',').map(|x| x.trim().parse().unwrap_or_else(|_| usage())).collect();
                if c.len() != 8 {
                    usage();
                }
                f.wdl.as_.copy_from_slice(&c[..4]);
                f.wdl.bs.copy_from_slice(&c[4..]);
            }
            _ => return false,
        }
        true
    }

    fn next_flag(&mut self) -> Option<String> {
        self.0.pop_front()
    }
    fn value<T: std::str::FromStr>(&mut self, flag: &str) -> T {
        let v = self.0.pop_front().unwrap_or_else(|| {
            eprintln!("{flag} needs a value");
            usage()
        });
        v.parse().unwrap_or_else(|_| {
            eprintln!("bad value for {flag}: {v}");
            usage()
        })
    }
}

fn main() {
    let mut opts = Opts(std::env::args().skip(1).collect());
    match opts.next_flag().as_deref() {
        Some("parity") => {
            let mut a = parity::Args {
                engine: "build/ironfang".into(),
                out_dir: "train/bullet/checkpoints".into(),
                random_positions: 400,
                // puzzles from the open database of lichess.org (CC0)
                fen_file: Some("tests/data/puzzles.csv".into()),
                seed: 1,
            };
            while let Some(f) = opts.next_flag() {
                match f.as_str() {
                    "--engine" => a.engine = opts.value(&f),
                    "--fens" => a.fen_file = Some(opts.value(&f)),
                    "--no-fens" => a.fen_file = None,
                    "--random" => a.random_positions = opts.value(&f),
                    "--seed" => a.seed = opts.value(&f),
                    "--out" => a.out_dir = opts.value(&f),
                    _ => usage(),
                }
            }
            if !parity::run(a) {
                std::process::exit(1);
            }
        }
        Some("train") => {
            let mut a = train::Args::default();
            while let Some(f) = opts.next_flag() {
                match f.as_str() {
                    "--data" => a.data.push(opts.value(&f)),
                    "--exclude" => a.exclude = Some(opts.value(&f)),
                    "--out" => a.out_dir = opts.value(&f),
                    "--name" => a.name = opts.value(&f),
                    "--superbatches" => a.superbatches = opts.value(&f),
                    "--batch-size" => a.batch_size = opts.value(&f),
                    "--batches-per-sb" => a.batches_per_superbatch = opts.value(&f),
                    "--lr" => a.lr = opts.value(&f),
                    "--final-lr" => a.final_lr = opts.value(&f),
                    "--warmup" => a.warmup_batches = opts.value(&f),
                    "--wdl-start" => a.wdl_start = opts.value(&f),
                    "--wdl-end" => a.wdl_end = opts.value(&f),
                    "--save-rate" => a.save_rate = opts.value(&f),
                    "--threads" => a.threads = opts.value(&f),
                    "--buffer-mb" => a.buffer_mb = opts.value(&f),
                    "--seed" => a.seed = opts.value(&f),
                    "--resume" => a.resume = Some(opts.value(&f)),
                    "--start-sb" => a.start_superbatch = opts.value(&f),
                    _ if opts.filter_flag(&f, &mut a.filter) => {}
                    _ => usage(),
                }
            }
            train::run(a);
        }
        Some("consumed") => {
            let t = train::Args::default();
            let mut a = consumed::Args {
                data: Vec::new(),
                exclude: None,
                seed: t.seed,
                threads: t.threads,
                buffer_mb: t.buffer_mb,
                segments: Vec::new(),
                margin_groups: 2,
                count_threads: 14,
                counts: None,
                out: String::new(),
                filter: data::Filter::default(),
            };
            while let Some(f) = opts.next_flag() {
                match f.as_str() {
                    "--data" => a.data.push(opts.value(&f)),
                    "--exclude" => a.exclude = Some(opts.value(&f)),
                    "--seed" => a.seed = opts.value(&f),
                    "--threads" => a.threads = opts.value(&f),
                    "--buffer-mb" => a.buffer_mb = opts.value(&f),
                    "--margin-groups" => a.margin_groups = opts.value(&f),
                    "--count-threads" => a.count_threads = opts.value(&f),
                    "--counts" => a.counts = Some(opts.value(&f)),
                    "--out" => a.out = opts.value(&f),
                    "--segment" => {
                        let v: String = opts.value(&f);
                        let p: Vec<usize> = v.split(':').map(|x| x.parse().unwrap_or_else(|_| usage())).collect();
                        if p.len() != 2 {
                            usage();
                        }
                        a.segments.push((p[0], p[1]));
                    }
                    _ if opts.filter_flag(&f, &mut a.filter) => {}
                    _ => usage(),
                }
            }
            if a.out.is_empty() {
                usage();
            }
            consumed::run(a);
        }
        Some("export") => {
            let (Some(ckpt), Some(out)) = (opts.next_flag(), opts.next_flag()) else { usage() };
            train::export_checkpoint(&ckpt, &out);
        }
        _ => usage(),
    }
}
