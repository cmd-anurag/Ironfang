//! K32H3 network definition, mirroring the engine's `src/nnue/` (`NNUE::evaluate`) exactly.
//!
//! Integer pipeline in the engine (per position, stm = side to move; H = `HIDDEN`, the L1 width):
//!   acc   = ft_bias + sum ft_w[feature]                      int16, scale 255
//!   ft    = (clamp(acc[i],0,255) * clamp(acc[i+H/2],0,255)) >> 9  for us, then them (H x u8)
//!   fc0   = (W0 . ft + B0) >> 7          W0 i8 (scale 128), B0 i32 (scale 16384)
//!   skip  = fc0[30] - fc0[31]
//!   a0    = [clamp(fc0)^2 >> 7, clamp(fc0)]                  clamp to [0,127], 64 x u8
//!   fc1   = (W1 . a0 + B1) >> 6          W1 i8 (scale 64),  B1 i32 (scale 8192)
//!   a1    = [clamp(fc1)^2 >> 7, clamp(fc1)]
//!   out   = W2 . [a0, a1] + B2 + 128 * skip                  W2 i8 (scale 128), B2 i32 (scale 16384)
//!   eval  = out * 600 / 4096            (internal Value, truncated toward zero)
//!
//! The float graph below uses natural units where every activation is the integer value / 128:
//!   x  = a0*a1 * 65025/65536          (a = clamp(acc, 0, 1))
//!   z0 = W0 x + b0,   h0 = [c0^2, c0],  c0 = clamp(z0, 0, 127/128)
//!   z1 = W1 h0 + b1,  h1 = [c1^2, c1]
//!   y  = W2 [h0, h1] + b2 + z0[30] - z0[31]
//!   eval = 2400 * y
//! With `Mode::Exact` the graph also applies the engine's rounding and shifts, so for weights that
//! already sit on the quantisation grid it reproduces the engine bit for bit (see parity.rs).

use bullet_compiler::model::ModelNode;
use bullet_lib::game::formats::bulletformat::ChessBoard;
use bullet_trainer::model::{DenseInput, SparseInput};
use bullet_trainer::model::{InitSettings, ModelDefinition, ModelInputs};

/// Feature-transformer width (the engine's L1, `NNUE_HIDDEN`), fixed at compile time:
/// `IRONFANG_L1=768 cargo build ...`. There is no default. Must match the engine build (CMake IRONFANG_L1).
pub const HIDDEN: usize = match option_env!("IRONFANG_L1") {
    Some(s) => parse_usize(s),
    None => panic!("set IRONFANG_L1 to the width of the first layer, for example IRONFANG_L1=768"),
};
const _: () = assert!(HIDDEN >= 64 && HIDDEN % 64 == 0, "IRONFANG_L1 must be a positive multiple of 64");
pub const HALF: usize = HIDDEN / 2;
pub const FC0_OUT: usize = 32;
pub const FC1_OUT: usize = 32;
pub const STACKS: usize = 32;

const fn parse_usize(s: &str) -> usize {
    let b = s.as_bytes();
    let (mut i, mut n) = (0, 0);
    while i < b.len() {
        assert!(b[i].is_ascii_digit(), "IRONFANG_L1 must be a number");
        n = n * 10 + (b[i] - b'0') as usize;
        i += 1;
    }
    n
}

pub const KING_BUCKETS: usize = 32;
pub const REGIMES: usize = 3;
pub const BUCKETS: usize = KING_BUCKETS * REGIMES; // 96
/// Training planes per bucket: 5 piece types x 2 colours + own king + opponent king.
pub const PLANES_TRAIN: usize = 12 * 64; // 768
/// Exported planes per bucket: own and opponent king share plane 10 (the own king square is
/// fixed by the bucket, so the two never collide).
pub const PLANES_EXPORT: usize = 11 * 64; // 704
pub const INPUTS_TRAIN: usize = BUCKETS * PLANES_TRAIN; // 73,728
pub const INPUTS_EXPORT: usize = BUCKETS * PLANES_EXPORT; // 67,584
pub const MAX_ACTIVE: usize = 32;

/// Internal Value per unit of the float output `y`: 16384 * 600 / 4096.
pub const OUTPUT_SCALE: f32 = 2400.0;

/// Weight names in the bullet graph.
pub mod names {
    pub const FT_W: &str = "ft/w";
    pub const FT_F: &str = "ft/f"; // factoriser, shared across the 96 buckets
    pub const FT_B: &str = "ft/b";
    pub const L0_W: &str = "l0/w";
    pub const L0_B: &str = "l0/b";
    pub const L0F_W: &str = "l0f/w"; // factoriser, shared across the 32 stacks
    pub const L0F_B: &str = "l0f/b";
    pub const L1_W: &str = "l1/w";
    pub const L1_B: &str = "l1/b";
    pub const L2_W: &str = "l2/w";
    pub const L2_B: &str = "l2/b";
}

/// King bucket of an oriented king square (a1 = 0 from the perspective's own side, king mirrored
/// onto files e-h): one bucket per square, counted from the own back rank (e1 = 0, ..., h8 = 31).
/// Same numbering as the engine's `InputRows` (`src/nnue/accumulator.cpp`).
pub fn king_bucket(ksq: usize) -> usize {
    debug_assert!(ksq % 8 >= 4);
    (ksq / 8) * 4 + ksq % 8 - 4
}

/// Oriented king square of each king bucket (inverse of `king_bucket`).
pub fn king_bucket_square(kb: usize) -> usize {
    (kb / 4) * 8 + kb % 4 + 4
}

/// Board in a fixed perspective: `side[0]` = pieces of the perspective's owner, squares a1 = 0.
/// Built from bullet's `ChessBoard`, which is stored from the side to move's point of view.
#[derive(Clone, Copy)]
struct View {
    /// [colour][piece type 0..6] bitboards, colour 0 = "us" for this view
    bb: [[u64; 6]; 2],
}

fn views(pos: &ChessBoard) -> (View, View) {
    let mut stm = View { bb: [[0; 6]; 2] };
    for (pc, sq) in *pos {
        stm.bb[usize::from(pc >> 3)][usize::from(pc & 7)] |= 1u64 << sq;
    }
    let mut ntm = View { bb: [[0; 6]; 2] };
    for c in 0..2 {
        for p in 0..6 {
            ntm.bb[c][p] = stm.bb[1 - c][p].swap_bytes();
        }
    }
    (stm, ntm)
}

/// Material regime of a perspective: 2 = opponent has a queen, 1 = any queen or rook, 0 = neither.
fn regime(v: &View) -> usize {
    const Q: usize = 4;
    const R: usize = 3;
    if v.bb[1][Q] != 0 {
        2
    } else if (v.bb[0][Q] | v.bb[0][R] | v.bb[1][R]) != 0 {
        1
    } else {
        0
    }
}

/// Training feature indices (0..INPUTS_TRAIN) for one perspective.
fn features(v: &View, mut f: impl FnMut(usize)) {
    let ksq = v.bb[0][5].trailing_zeros() as usize;
    let hflip = if ksq % 8 < 4 { 7 } else { 0 };
    let kb = king_bucket(ksq ^ hflip);
    let base = (regime(v) * KING_BUCKETS + kb) * PLANES_TRAIN;
    for c in 0..2 {
        for p in 0..6 {
            // plane: friendly piece = 2p, enemy = 2p+1 for P..Q; own king = 10, opponent king = 11
            let plane = if p == 5 { 10 + c } else { 2 * p + c };
            let mut bb = v.bb[c][p];
            while bb != 0 {
                let sq = bb.trailing_zeros() as usize;
                bb &= bb - 1;
                f(base + plane * 64 + (sq ^ hflip));
            }
        }
    }
}

/// Layer-stack index: 8 piece-count buckets x (own queen, opponent queen).
fn stack(stm: &View) -> usize {
    let pieces: u32 = stm.bb.iter().flatten().map(|b| b.count_ones()).sum();
    let pc = ((pieces as usize).saturating_sub(1) / 4).min(7);
    let q = (usize::from(stm.bb[0][4] != 0) << 1) | usize::from(stm.bb[1][4] != 0);
    pc * 4 + q
}

/// Fill the sparse inputs for one position. Unused slots are -1.
pub fn map_position(pos: &ChessBoard, stm_out: &mut [i32], ntm_out: &mut [i32], bucket_out: &mut [i32]) {
    let (stm, ntm) = views(pos);
    for (view, out) in [(&stm, stm_out), (&ntm, ntm_out)] {
        let mut n = 0;
        features(view, |idx| {
            out[n] = idx as i32;
            n += 1;
        });
        out[n..].fill(-1);
    }
    bucket_out[0] = stack(&stm) as i32;
}

pub type Inputs = (((SparseInput, SparseInput), SparseInput), DenseInput<f32>);

pub fn inputs() -> ModelInputs<Inputs> {
    ModelInputs::default()
        .add_sparse("stm", (INPUTS_TRAIN, 1), MAX_ACTIVE)
        .add_sparse("ntm", (INPUTS_TRAIN, 1), MAX_ACTIVE)
        .add_sparse("bucket", (STACKS, 1), 1)
        .add_dense("target", (1, 1))
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Mode {
    /// Plain float graph, used for training.
    Float,
    /// Float graph plus the engine's rounding/truncation (straight-through gradients).
    /// Exact only for weights on the quantisation grid; used by the parity test.
    Exact,
}

/// Loss settings (see `loss` in the graph): the WDL-space power loss of nnue-pytorch, Stockfish's trainer.
#[derive(Clone, Copy, Debug)]
pub struct LossParams {
    pub offset: f32,
    pub scaling: f32,
    pub power: f32,
}

impl Default for LossParams {
    fn default() -> Self {
        // The former defaults of nnue-pytorch (in_offset, in_scaling, pow_exp).
        Self { offset: 270.0, scaling: 340.0, power: 2.5 }
    }
}

/// Initial FT weight stdev (sparse input, ~32 active features).
const FT_INIT_STDEV: f32 = 0.25;

pub fn definition(mode: Mode, loss: LossParams) -> ModelDefinition {
    let inputs = inputs();
    ModelDefinition::build(&inputs, |b, (((stm, ntm), bucket), target)| {
        use names::*;
        let exact = mode == Mode::Exact;

        let ft_w =
            b.new_weights(FT_W, (HIDDEN, INPUTS_TRAIN), InitSettings::Normal { mean: 0.0, stdev: FT_INIT_STDEV });
        let ft_f = b.new_weights(FT_F, (HIDDEN, PLANES_TRAIN), InitSettings::Zeroed);
        let ft_b = b.new_weights(FT_B, (HIDDEN, 1), InitSettings::Zeroed);
        let ft = ft_w + ft_f.repeat(BUCKETS);

        let l0 = b.new_affine("l0/", HIDDEN, STACKS * FC0_OUT);
        let l0f = b.new_affine("l0f/", HIDDEN, FC0_OUT);
        let l1 = b.new_affine("l1/", 2 * FC0_OUT, STACKS * FC1_OUT);
        let l2 = b.new_affine("l2/", 2 * FC0_OUT + 2 * FC1_OUT, STACKS);

        // Pairwise-multiplied feature transformer for one perspective.
        let half = |inp, start: usize| {
            let mut acc = ft.slice_rows(start, start + HALF).matmul(inp) + ft_b.slice_rows(start, start + HALF);
            if exact {
                acc = acc.faux_quantise(255.0, true);
            }
            acc.crelu()
        };
        let perspective = |inp| {
            let prod = half(inp, 0) * half(inp, HALF);
            if exact {
                // (A0 * A1) >> 9 with A = 255 a; the +1/1024 guards truncation against f32 error
                ((prod * (65025.0 / 512.0)) + 1.0 / 1024.0).faux_quantise(1.0, false) * (1.0 / 128.0)
            } else {
                prod * (65025.0 / 65536.0)
            }
        };
        let x = perspective(stm).concat(perspective(ntm));

        let z0 = floor128(l0.forward(x).select(bucket) + l0f.forward(x), exact);
        let skip = z0.slice_rows(30, 31) - z0.slice_rows(31, 32);
        let h0 = act(z0, exact);
        let z1 = floor128(l1.forward(h0).select(bucket), exact);
        let h1 = act(z1, exact);
        let y = l2.forward(h0.concat(h1)).select(bucket) + skip;

        // WDL-space loss on the internal Value (target already blended in the data mapper).
        let p = y * OUTPUT_SCALE;
        let q = 0.5 * (1.0 + (wdl(p, loss) - wdl(-1.0 * p, loss)));
        let l = q.power_error(target, loss.power).reduce_sum_batch();

        (Some(l), vec![("output".to_string(), y)])
    })
}

/// Integer `v >> shift` in natural units: floor(128 z) / 128.
fn floor128(z: ModelNode<'_>, exact: bool) -> ModelNode<'_> {
    if exact {
        // trunc == floor for positive arguments; |128 z| stays far below 65536
        ((z * 128.0) + 65536.0).faux_quantise(1.0, false) * (1.0 / 128.0) - 512.0
    } else {
        z
    }
}

/// Dual activation [clamp(z)^2, clamp(z)] with clamp to [0, 127/128]; the square is `(c*c) >> 7`.
fn act(z: ModelNode<'_>, exact: bool) -> ModelNode<'_> {
    let c = z.max(0.0).min(127.0 / 128.0);
    let sq = if exact { (c * c).faux_quantise(128.0, false) } else { c * c };
    sq.concat(c)
}

fn wdl(v: ModelNode<'_>, loss: LossParams) -> ModelNode<'_> {
    ((v - loss.offset) * (1.0 / loss.scaling)).sigmoid()
}
