//! Random-weight parity test: export random weights, then compare Ironfang's `eval` (raw internal
//! Value) with bullet's forward pass on the same positions.
//!
//! The weights are drawn on the quantisation grid (k/255, k/128, ...), so export is lossless and
//! the `Mode::Exact` graph must match the engine exactly on every position. This checks the
//! feature mapping, king-plane merge, factoriser coalescing, byte layout, layer-stack selection
//! and every scale/shift. The training graph (`Mode::Float`) is also reported; it differs only by
//! the integer floors, so its error should be small.

use std::{
    io::{BufRead, Write},
    path::Path,
    process::{Command, Stdio},
};

use bullet_compiler::tensor::TValue;
use bullet_lib::game::formats::bulletformat::ChessBoard;
use bullet_trainer::{
    model::{ModelDefinition, ModelEvaluator, ModelWeights},
    run::{DefaultDevice, HostPool},
};

use crate::{
    arch::{self, FC0_OUT, FC1_OUT, HIDDEN, INPUTS_TRAIN, LossParams, Mode, OUTPUT_SCALE, PLANES_TRAIN, STACKS, names},
    data::{self, TargetParams},
    export,
};

pub struct Args {
    pub engine: String,
    pub out_dir: String,
    pub random_positions: usize,
    pub fen_file: Option<String>,
    pub seed: u64,
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        // xorshift64*
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }
    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }
    /// Uniform integer in [lo, hi].
    fn int(&mut self, lo: i64, hi: i64) -> i64 {
        lo + self.below((hi - lo + 1) as u64) as i64
    }
}

/// `n` values k / scale with k uniform in [lo, hi].
fn grid(rng: &mut Rng, n: usize, lo: i64, hi: i64, scale: f32) -> Vec<f32> {
    (0..n).map(|_| rng.int(lo, hi) as f32 / scale).collect()
}

/// Random on-grid weights. Ranges keep every activation range populated (clipped low, clipped
/// high and in between) and keep each coalesced weight inside its integer type.
fn random_weights(defn: &ModelDefinition, rng: &mut Rng) -> ModelWeights {
    let mut w = ModelWeights::zeroed(defn);
    let mut set = |id: &str, v: Vec<f32>| assert!(w.set(id, TValue::F32(v)), "bad weight {id}");
    set(names::FT_W, grid(rng, HIDDEN * INPUTS_TRAIN, -64, 64, 255.0));
    set(names::FT_F, grid(rng, HIDDEN * PLANES_TRAIN, -24, 24, 255.0));
    set(names::FT_B, grid(rng, HIDDEN, -40, 160, 255.0));
    set(names::L0_W, grid(rng, STACKS * FC0_OUT * HIDDEN, -12, 12, 128.0));
    set(names::L0F_W, grid(rng, FC0_OUT * HIDDEN, -12, 12, 128.0));
    set(names::L0_B, grid(rng, STACKS * FC0_OUT, -128 * 64, 128 * 64, 16384.0));
    set(names::L0F_B, grid(rng, FC0_OUT, -128 * 32, 128 * 32, 16384.0));
    set(names::L1_W, grid(rng, STACKS * FC1_OUT * 2 * FC0_OUT, -20, 20, 64.0));
    set(names::L1_B, grid(rng, STACKS * FC1_OUT, -64 * 64, 64 * 64, 8192.0));
    set(names::L2_W, grid(rng, STACKS * (2 * FC0_OUT + 2 * FC1_OUT), -127, 127, 128.0));
    set(names::L2_B, grid(rng, STACKS, -16384 * 4, 16384 * 4, 16384.0));
    w
}

/// Random piece placement: kings not adjacent, no pawns on the back ranks, up to 32 pieces.
/// Legality beyond that does not matter for a static eval.
fn random_fen(rng: &mut Rng) -> String {
    let mut board = [None::<char>; 64]; // a8 = 0
    let wk = rng.below(64) as usize;
    let bk = loop {
        let s = rng.below(64) as usize;
        let (df, dr) = ((s % 8).abs_diff(wk % 8), (s / 8).abs_diff(wk / 8));
        if df > 1 || dr > 1 {
            break s;
        }
    };
    board[wk] = Some('K');
    board[bk] = Some('k');
    let extra = rng.below(31);
    for _ in 0..extra {
        let pc = b"PPPPNNBBRRQPpppnnbbrrqp"[rng.below(23) as usize] as char;
        let sq = rng.below(64) as usize;
        let rank8 = sq / 8; // 0 = rank 8
        if board[sq].is_some() || (pc.eq_ignore_ascii_case(&'p') && (rank8 == 0 || rank8 == 7)) {
            continue;
        }
        board[sq] = Some(pc);
    }
    let mut fen = String::new();
    for r in 0..8 {
        let mut empty = 0;
        for f in 0..8 {
            match board[r * 8 + f] {
                Some(c) => {
                    if empty > 0 {
                        fen.push_str(&empty.to_string());
                        empty = 0;
                    }
                    fen.push(c);
                }
                None => empty += 1,
            }
        }
        if empty > 0 {
            fen.push_str(&empty.to_string());
        }
        if r < 7 {
            fen.push('/');
        }
    }
    fen.push_str(if rng.below(2) == 0 { " w - - 0 1" } else { " b - - 0 1" });
    fen
}

/// FENs from a CSV with a `fen` column, or one FEN per line.
fn read_fens(path: &str) -> Vec<String> {
    let text = std::fs::read_to_string(path).unwrap_or_else(|e| panic!("reading {path}: {e}"));
    let mut lines = text.lines();
    let header = lines.next().unwrap_or_default();
    match header.split(',').position(|h| h == "fen") {
        Some(col) => lines.filter_map(|l| l.split(',').nth(col).map(str::to_string)).collect(),
        None => text.lines().map(str::trim).filter(|l| !l.is_empty()).map(str::to_string).collect(),
    }
}

/// Raw internal evals from the engine's `eval` command (fresh accumulator refresh).
fn engine_evals(engine: &str, net: &Path, fens: &[String]) -> Vec<i64> {
    let mut child = Command::new(engine)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::inherit())
        .spawn()
        .unwrap_or_else(|e| panic!("starting {engine}: {e}"));
    // Feed stdin from a thread: writing everything before reading would deadlock once both pipes fill.
    let mut stdin = child.stdin.take().unwrap();
    let mut cmds = format!("uci\nsetoption name EvalFile value {}\nisready\n", net.display());
    for fen in fens {
        cmds.push_str(&format!("position fen {fen}\neval\n"));
    }
    cmds.push_str("quit\n");
    let writer = std::thread::spawn(move || stdin.write_all(cmds.as_bytes()).unwrap());
    let stdout = std::io::BufReader::new(child.stdout.take().unwrap());
    let mut loaded = false;
    let mut evals = Vec::new();
    for line in stdout.lines() {
        let line = line.unwrap();
        if line.contains("NNUE loaded successfully from") && line.contains(&*net.to_string_lossy()) {
            loaded = line.contains("K32H3");
        }
        if let Some(raw) = line.split("raw=").nth(1) {
            evals.push(raw.split_whitespace().next().unwrap().parse().unwrap());
        }
    }
    writer.join().unwrap();
    child.wait().unwrap();
    assert!(loaded, "engine did not load {} as a K32H3 net", net.display());
    assert_eq!(evals.len(), fens.len(), "engine returned {} evals for {} positions", evals.len(), fens.len());
    evals
}

/// Engine output from the float `y`: the integer `out` is 16384 y, then out * 600 / 4096.
fn to_internal(y: f32) -> i64 {
    let out = (f64::from(y) * 16384.0).round() as i64;
    out * 600 / 4096
}

fn bullet_outputs(mode: Mode, weights: &ModelWeights, boards: &[ChessBoard]) -> Vec<f32> {
    let defn = arch::definition(mode, LossParams::default());
    let device = DefaultDevice::new(0).unwrap();
    let pool = HostPool::new(device.clone());
    let mut evaluator = ModelEvaluator::new(&defn, device.clone()).unwrap();
    evaluator.load_weights(weights).unwrap();
    let mapper = data::mapper(bullet_lib::wdl::ConstantWDL { value: 0.0 }, TargetParams::default());
    boards
        .iter()
        .map(|pos| {
            let inputs = mapper.map(&pool, &[*pos], Default::default(), 1).unwrap().to_device(&device).unwrap();
            let out = evaluator.evaluate(&inputs).unwrap().get("output").unwrap();
            out.to_host().unwrap().f32()[0]
        })
        .collect()
}

pub fn run(args: Args) -> bool {
    let mut rng = Rng(args.seed.max(1));
    let mut fens: Vec<String> = args.fen_file.as_deref().map(read_fens).unwrap_or_default();
    fens.extend((0..args.random_positions).map(|_| random_fen(&mut rng)));
    let boards: Vec<ChessBoard> =
        fens.iter().map(|f| format!("{f} | 0 | 0.5").parse().unwrap_or_else(|e| panic!("{f}: {e}"))).collect();

    println!("parity: {} positions, seed {}, L1 {HIDDEN}", fens.len(), args.seed);
    let defn = arch::definition(Mode::Exact, LossParams::default());
    let weights = random_weights(&defn, &mut rng);
    let (bytes, stats) = export::export(&weights);
    assert_eq!(stats.saturated, 0, "random weights must export losslessly");
    std::fs::create_dir_all(&args.out_dir).unwrap();
    let net = Path::new(&args.out_dir).join("parity-random.nnue");
    std::fs::write(&net, &bytes).unwrap();
    println!("exported {} bytes to {}", bytes.len(), net.display());

    let engine = engine_evals(&args.engine, &net, &fens);
    let exact = bullet_outputs(Mode::Exact, &weights, &boards);
    let float = bullet_outputs(Mode::Float, &weights, &boards);

    let mut mismatches = 0;
    let mut max_frac = 0f64;
    let (mut sum_err, mut max_err, mut sum_abs) = (0f64, 0f64, 0f64);
    for i in 0..fens.len() {
        let scaled = f64::from(exact[i]) * 16384.0;
        max_frac = max_frac.max((scaled - scaled.round()).abs());
        let e = to_internal(exact[i]);
        if e != engine[i] {
            mismatches += 1;
            if mismatches <= 10 {
                println!("MISMATCH {}: engine {} bullet {} ({})", i, engine[i], e, fens[i]);
            }
        }
        let err = (f64::from(float[i] * OUTPUT_SCALE) - engine[i] as f64).abs();
        sum_err += err;
        max_err = max_err.max(err);
        sum_abs += (engine[i] as f64).abs();
    }
    let n = fens.len() as f64;
    let distinct = {
        let mut v = engine.clone();
        v.sort_unstable();
        v.dedup();
        v.len()
    };
    println!("engine evals: mean |eval| {:.0}, {} distinct values", sum_abs / n, distinct);
    println!(
        "exact graph : {mismatches} mismatches / {} (max distance of 16384y from an integer: {max_frac:.2e})",
        fens.len()
    );
    println!("float graph : mean |err| {:.1}, max |err| {:.1} (internal units)", sum_err / n, max_err);
    let ok = mismatches == 0 && distinct > fens.len() / 2;
    println!("{}", if ok { "PARITY OK" } else { "PARITY FAILED" });
    ok
}
