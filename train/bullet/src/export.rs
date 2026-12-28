//! Writes the exact byte layout `NNUE::loadBuffer` expects for a K32H3 net with H = `HIDDEN`
//! (136,194 H + 77,952 bytes: 69,809,280 at H = 512):
//!
//!   i16 ft_bias[H]
//!   i16 ft_weight[67584][H]                   (feature-major, 704 planes per bucket)
//!   32 x { i32 fc0_b[32]; i8 fc0_w[32][H]; i32 fc1_b[32]; i8 fc1_w[32][64];
//!          i32 fc2_b;     i8 fc2_w[128] }
//!
//! bullet stores a (rows x cols) weight column-major: element (r, c) is at `c * rows + r`.

use bullet_trainer::model::ModelWeights;

use crate::arch::{
    self, BUCKETS, FC0_OUT, FC1_OUT, HIDDEN, INPUTS_EXPORT, KING_BUCKETS, PLANES_EXPORT, PLANES_TRAIN, STACKS, names,
};

pub const FILE_SIZE: usize = 2 * HIDDEN
    + 2 * INPUTS_EXPORT * HIDDEN
    + STACKS * (4 * FC0_OUT + FC0_OUT * HIDDEN + 4 * FC1_OUT + FC1_OUT * 2 * FC0_OUT + 4 + 2 * FC0_OUT + 2 * FC1_OUT);

#[derive(Default, Debug)]
pub struct ExportStats {
    /// Weights that fell outside their integer range and were saturated.
    pub saturated: usize,
    /// Per layer: (name, saturated count, max |integer value| before saturation).
    pub layers: Vec<(&'static str, usize, f32)>,
    cur: usize,
}

impl ExportStats {
    /// Makes `layer` the one that following `q` calls count against.
    fn begin(&mut self, layer: &'static str) {
        self.cur = self.layers.iter().position(|l| l.0 == layer).unwrap_or_else(|| {
            self.layers.push((layer, 0, 0.0));
            self.layers.len() - 1
        });
    }

    /// One line per layer with saturated weights, e.g. "fc0_w 50 (max 140)".
    pub fn summary(&self) -> String {
        let parts: Vec<String> =
            self.layers.iter().filter(|l| l.1 > 0).map(|(n, c, m)| format!("{n} {c} (max {m})")).collect();
        parts.join(", ")
    }
}

fn get<'a>(w: &'a ModelWeights, id: &str) -> &'a [f32] {
    w.get(id).values.f32()
}

/// Round to the integer grid and saturate into [lo, hi].
fn q(v: f32, scale: f32, lo: f32, hi: f32, stats: &mut ExportStats) -> f32 {
    let r = (v * scale).round();
    let layer = &mut stats.layers[stats.cur];
    layer.2 = layer.2.max(r.abs());
    if r < lo || r > hi {
        stats.saturated += 1;
        layer.1 += 1;
    }
    r.clamp(lo, hi)
}

const _: () = assert!(FILE_SIZE == 136_194 * HIDDEN + 77_952);

pub fn export(w: &ModelWeights) -> (Vec<u8>, ExportStats) {
    let mut s = ExportStats::default();
    let mut out = Vec::with_capacity(FILE_SIZE);
    let i16q = |v: f32, s: &mut ExportStats| q(v, 255.0, -32768.0, 32767.0, s) as i16;
    let i8q = |v: f32, scale: f32, s: &mut ExportStats| q(v, scale, -128.0, 127.0, s) as i8;
    let i32q = |v: f32, scale: f32, s: &mut ExportStats| q(v, scale, i32::MIN as f32, i32::MAX as f32, s) as i32;

    // Feature transformer.
    s.begin("ft_b");
    for &b in get(w, names::FT_B) {
        out.extend_from_slice(&i16q(b, &mut s).to_le_bytes());
    }
    let ft_w = get(w, names::FT_W);
    let ft_f = get(w, names::FT_F);
    assert_eq!(ft_w.len(), HIDDEN * arch::INPUTS_TRAIN);
    assert_eq!(ft_f.len(), HIDDEN * PLANES_TRAIN);
    s.begin("ft_w");
    for bucket in 0..BUCKETS {
        let own_king_sq = arch::king_bucket_square(bucket % KING_BUCKETS);
        for plane in 0..PLANES_EXPORT / 64 {
            for sq in 0..64 {
                // Export plane 10 holds the opponent king everywhere except the bucket's own king square.
                let train_plane = if plane < 10 {
                    plane
                } else if sq == own_king_sq {
                    10
                } else {
                    11
                };
                let feat = train_plane * 64 + sq;
                let col = &ft_w[(bucket * PLANES_TRAIN + feat) * HIDDEN..][..HIDDEN];
                let fac = &ft_f[feat * HIDDEN..][..HIDDEN];
                for h in 0..HIDDEN {
                    out.extend_from_slice(&i16q(col[h] + fac[h], &mut s).to_le_bytes());
                }
            }
        }
    }

    // Layer stacks.
    let (l0w, l0b, l0fw, l0fb) = (get(w, names::L0_W), get(w, names::L0_B), get(w, names::L0F_W), get(w, names::L0F_B));
    let (l1w, l1b) = (get(w, names::L1_W), get(w, names::L1_B));
    let (l2w, l2b) = (get(w, names::L2_W), get(w, names::L2_B));
    let (in0, in1, in2) = (HIDDEN, 2 * FC0_OUT, 2 * FC0_OUT + 2 * FC1_OUT);
    let (rows0, rows1, rows2) = (STACKS * FC0_OUT, STACKS * FC1_OUT, STACKS);
    for st in 0..STACKS {
        s.begin("fc0_b");
        for o in 0..FC0_OUT {
            let v = l0b[st * FC0_OUT + o] + l0fb[o];
            out.extend_from_slice(&i32q(v, 16384.0, &mut s).to_le_bytes());
        }
        s.begin("fc0_w");
        for o in 0..FC0_OUT {
            for i in 0..in0 {
                let v = l0w[i * rows0 + st * FC0_OUT + o] + l0fw[i * FC0_OUT + o];
                out.push(i8q(v, 128.0, &mut s) as u8);
            }
        }
        s.begin("fc1_b");
        for o in 0..FC1_OUT {
            out.extend_from_slice(&i32q(l1b[st * FC1_OUT + o], 8192.0, &mut s).to_le_bytes());
        }
        s.begin("fc1_w");
        for o in 0..FC1_OUT {
            for i in 0..in1 {
                out.push(i8q(l1w[i * rows1 + st * FC1_OUT + o], 64.0, &mut s) as u8);
            }
        }
        s.begin("fc2_b");
        out.extend_from_slice(&i32q(l2b[st], 16384.0, &mut s).to_le_bytes());
        s.begin("fc2_w");
        for i in 0..in2 {
            out.push(i8q(l2w[i * rows2 + st], 128.0, &mut s) as u8);
        }
    }

    assert_eq!(out.len(), FILE_SIZE);
    (out, s)
}
