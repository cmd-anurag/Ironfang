//! Binpack loading, filtering and the input/target mapper.

use bullet_lib::{
    game::formats::bulletformat::{BulletFormat, ChessBoard},
    wdl::WdlScheduler,
};
use bullet_trainer::model::ModelInputsMapper;
use rand::Rng;
use sfbinpack::{
    TrainingDataEntry,
    chess::{r#move::MoveType, piece::Piece, piecetype::PieceType, position::Position},
};

use crate::{arch, binpack::ShuffledLoader};

/// Stockfish's "no score" marker.
pub const VALUE_NONE: i16 = 32002;

/// Best move is a capture, en passant or promotion: the position is not quiet.
pub fn is_noisy(e: &TrainingDataEntry) -> bool {
    match e.mv.mtype() {
        MoveType::Promotion | MoveType::EnPassant => true,
        MoveType::Normal => e.pos.piece_at(e.mv.to()) != Piece::none(),
        MoveType::Castle => false,
    }
}

/// P + 3N + 3B + 5R + 9Q over both sides (Stockfish's WDL-model material).
pub fn material(pos: &Position) -> u32 {
    [(PieceType::Pawn, 1), (PieceType::Knight, 3), (PieceType::Bishop, 3), (PieceType::Rook, 5), (PieceType::Queen, 9)]
        .iter()
        .map(|&(pt, v)| pos.pieces_bb_type(pt).count() * v)
        .sum()
}

/// How the game result is checked against the score.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WdlMode {
    Off,
    /// Keep with probability P(result | score, material) (nnue-pytorch's `wld_filtered`).
    Prob,
    /// Keep with probability P(result | ..) / max_r P(r | ..): results the model calls most likely are
    /// always kept, so balanced drawn positions are not thinned out; only surprising results are.
    Relative,
}

impl std::str::FromStr for WdlMode {
    type Err = String;
    fn from_str(s: &str) -> Result<Self, String> {
        match s {
            "off" => Ok(Self::Off),
            "prob" => Ok(Self::Prob),
            "relative" => Ok(Self::Relative),
            _ => Err(format!("unknown WDL filter mode {s}")),
        }
    }
}

/// win = sigmoid((score - a) / b), loss = sigmoid((-score - a) / b), with a and b cubic in material.
#[derive(Clone, Copy, Debug)]
pub struct WdlModel {
    pub as_: [f64; 4],
    pub bs: [f64; 4],
}

impl Default for WdlModel {
    /// Stockfish 17's material-based model; `--wdl-model` replaces it.
    fn default() -> Self {
        Self {
            as_: [-37.45051876, 121.19101539, -132.78783573, 420.70576692],
            bs: [90.26261072, -137.26549898, 71.10130540, 51.35259597],
        }
    }
}

impl WdlModel {
    pub fn norm_material(material: u32) -> f64 {
        f64::from(material.clamp(17, 78)) / 58.0
    }

    pub fn params(&self, material: u32) -> (f64, f64) {
        let m = Self::norm_material(material);
        let p = |c: &[f64; 4]| ((c[0] * m + c[1]) * m + c[2]) * m + c[3];
        (p(&self.as_), p(&self.bs))
    }

    /// (loss, draw, win) probabilities for the side to move.
    pub fn wdl(&self, score: i16, material: u32) -> [f64; 3] {
        let (a, b) = self.params(material);
        let x = f64::from(score).clamp(-4000.0, 4000.0);
        let w = 1.0 / (1.0 + ((a - x) / b).exp());
        let l = 1.0 / (1.0 + ((a + x) / b).exp());
        [l, (1.0 - w - l).max(0.0), w]
    }

    pub fn keep_prob(&self, e: &TrainingDataEntry, mode: WdlMode) -> f64 {
        // Mate / TB scores are clamped to +-4000 like any other score (as in nnue-pytorch), so a
        // mate score in a lost or drawn game is dropped too.
        if mode == WdlMode::Off {
            return 1.0;
        }
        let p = self.wdl(e.score, material(&e.pos));
        let actual = p[(e.result.clamp(-1, 1) + 1) as usize];
        match mode {
            WdlMode::Prob => actual,
            WdlMode::Relative => actual / p.iter().copied().fold(f64::MIN, f64::max),
            WdlMode::Off => 1.0,
        }
    }
}

/// Which binpack entries are trained on.
#[derive(Clone, Copy, Debug)]
pub struct Filter {
    /// Skip positions before this game ply.
    pub min_ply: u16,
    /// Soft early-ply skipping: below this ply, keep with probability ((ply + 1 - min_ply) / (early_ply + 1 - min_ply))^2.
    pub early_ply: u16,
    /// Skip positions where the side to move is in check.
    pub skip_in_check: bool,
    /// Skip positions whose recorded best move is a capture or promotion (non-quiet).
    pub skip_noisy: bool,
    pub wdl_mode: WdlMode,
    pub wdl: WdlModel,
    /// Drop each remaining position with this probability (decorrelates neighbours in a game).
    pub random_skip: f64,
}

impl Default for Filter {
    fn default() -> Self {
        // Ply 0-7 positions are 89-100% duplicates in a 50M-position sample, ply 8-15 33-60%,
        // ply 16-23 6-14%, ply 24+ under 3%.
        Self {
            min_ply: 8,
            early_ply: 24,
            skip_in_check: true,
            skip_noisy: true,
            wdl_mode: WdlMode::Prob,
            wdl: WdlModel::default(),
            random_skip: 0.0,
        }
    }
}

impl Filter {
    /// The deterministic rules (everything but the random ones).
    pub fn keep_basic(&self, e: &TrainingDataEntry) -> bool {
        e.score != VALUE_NONE
            && e.ply >= self.min_ply
            && !(self.skip_in_check && e.pos.is_checked(e.pos.side_to_move()))
            && !(self.skip_noisy && is_noisy(e))
    }

    pub fn keep_prob(&self, e: &TrainingDataEntry) -> f64 {
        let mut p = 1.0 - self.random_skip;
        if e.ply < self.early_ply {
            let x = f64::from(e.ply + 1 - self.min_ply) / f64::from(self.early_ply + 1 - self.min_ply);
            p *= x * x;
        }
        p * self.wdl.keep_prob(e, self.wdl_mode)
    }

    /// Probability that `keep` keeps the entry.
    pub fn keep_chance(&self, e: &TrainingDataEntry) -> f64 {
        if self.keep_basic(e) { self.keep_prob(e).clamp(0.0, 1.0) } else { 0.0 }
    }

    pub fn keep(&self, e: &TrainingDataEntry) -> bool {
        if !self.keep_basic(e) {
            return false;
        }
        let p = self.keep_prob(e);
        p >= 1.0 || rand::rng().random_bool(p.max(0.0))
    }
}

pub fn loader(
    paths: &[String],
    exclude: Option<&str>,
    buffer_mb: usize,
    threads: usize,
    seed: u64,
    filter: Filter,
) -> ShuffledLoader<impl Fn(&TrainingDataEntry) -> bool + Clone + Send + Sync + 'static> {
    ShuffledLoader::new(paths, exclude, buffer_mb, threads, seed, move |e: &TrainingDataEntry| filter.keep(e))
}

/// Mate and tablebase scores mapped into a bounded, still monotone range.
pub fn remap_score(score: f32) -> f32 {
    let abs = score.abs();
    if abs < 15000.0 {
        return score;
    }
    let plies = if abs >= 30000.0 { (32000.0 - abs).max(0.0) } else { (26700.0 - abs).max(0.0) / 100.0 + 4.0 };
    let remapped = 4000.0 + 0.85f32.powf(plies) * 4000.0;
    remapped.copysign(score)
}

/// Win probability-like transform used on both sides of the loss.
pub fn wdl_space(v: f32, offset: f32, scaling: f32) -> f32 {
    let s = |x: f32| 1.0 / (1.0 + (-x).exp());
    0.5 * (1.0 + s((v - offset) / scaling) - s((-v - offset) / scaling))
}

/// Scaling of the score in the target: the former defaults of nnue-pytorch (out_offset, out_scaling).
#[derive(Clone, Copy, Debug)]
pub struct TargetParams {
    pub offset: f32,
    pub scaling: f32,
}

impl Default for TargetParams {
    fn default() -> Self {
        Self { offset: 270.0, scaling: 380.0 }
    }
}

/// `wdl` gives the weight of the game result in the target (0 = pure score).
pub fn mapper(wdl: impl WdlScheduler + 'static, target: TargetParams) -> ModelInputsMapper<ChessBoard> {
    ModelInputsMapper::build(&arch::inputs(), move |pos: &ChessBoard, step, (((stm, ntm), bucket), out)| {
        arch::map_position(pos, stm, ntm, bucket);
        let score = wdl_space(remap_score(f32::from(pos.score())), target.offset, target.scaling);
        let result = pos.result();
        let lambda = wdl.blend(step.batch(), step.superbatch(), step.final_superbatch());
        out[0] = lambda * result + (1.0 - lambda) * score;
    })
}
