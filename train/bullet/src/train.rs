//! Training run: sfbinpack data -> K32H3 net, exported as Ironfang .nnue at every save.

use bullet_lib::{
    trainer::schedule::lr::{self, LrScheduler},
    wdl,
};
use bullet_trainer::{
    model::ModelWeights,
    optimiser::{Optimiser, adam::AdamWParams},
    reader::ReadMapLoader,
    run::{DefaultDevice, TrainingSchedule, TrainingSteps, train},
};

use crate::{
    arch::{self, FC0_OUT, HIDDEN, LossParams, Mode, STACKS, names},
    coalesce::{self, CoalescedAdamW, Partner},
    data::{self, Filter, TargetParams},
    export,
};

#[derive(Clone, Debug)]
pub struct Args {
    pub data: Vec<String>,
    /// Chunk list (`ironfang-train consumed`) left out of the data, e.g. the chunks an earlier run saw.
    pub exclude: Option<String>,
    pub out_dir: String,
    pub name: String,
    pub superbatches: usize,
    pub batch_size: usize,
    pub batches_per_superbatch: usize,
    pub lr: f32,
    pub final_lr: f32,
    pub warmup_batches: usize,
    /// Weight of the game result in the target at the start / end (linear in between).
    pub wdl_start: f32,
    pub wdl_end: f32,
    pub save_rate: usize,
    pub threads: usize,
    pub buffer_mb: usize,
    pub filter: Filter,
    pub seed: u64,
    /// Checkpoint directory (containing optimiser_state/) to resume from.
    pub resume: Option<String>,
    pub start_superbatch: usize,
}

impl Default for Args {
    fn default() -> Self {
        Self {
            data: Vec::new(),
            exclude: None,
            out_dir: "train/bullet/checkpoints".to_string(),
            name: "k32h3".to_string(),
            superbatches: 400,
            batch_size: 16_384,
            batches_per_superbatch: 6104,
            lr: 1e-3,
            final_lr: 1e-5,
            warmup_batches: 1000,
            wdl_start: 0.0,
            wdl_end: 0.1,
            save_rate: 20,
            threads: 4,
            buffer_mb: 1024,
            filter: Filter::default(),
            seed: 42,
            resume: None,
            start_superbatch: 1,
        }
    }
}

type Ctx = bullet_lib::nn::ExecutionContext;

fn save(optimiser: &Optimiser<Ctx, CoalescedAdamW<Ctx>>, dir: &str) {
    let state = format!("{dir}/optimiser_state");
    std::fs::create_dir_all(&state).unwrap();
    optimiser.write_to_checkpoint(&state).unwrap();
    let weights = optimiser.cpu_weights().unwrap();
    let (bytes, stats) = export::export(&weights);
    std::fs::write(format!("{dir}/net.nnue"), bytes).unwrap();
    if stats.saturated > 0 {
        println!("warning: {} weights saturated on export: {}", stats.saturated, stats.summary());
    }
}

pub fn run(args: Args) {
    assert!(!args.data.is_empty(), "no --data given");
    println!("{args:#?}");
    println!("L1 (feature-transformer width): {HIDDEN}");

    let defn = arch::definition(Mode::Float, LossParams::default());
    let weights = ModelWeights::new(&defn, args.seed);
    let device = DefaultDevice::new(0).unwrap();
    let mut optimiser =
        Optimiser::<_, CoalescedAdamW<_>>::new(defn, weights, device, coalesce::Params::default()).unwrap();

    // Clip ranges keep every coalesced weight inside its integer type (see export.rs):
    // FT weight + factoriser <= 1.98 * 255 per feature, so 32 features + bias never overflow i16.
    let adam = |v: f32| AdamWParams { min_weight: -v, max_weight: v, ..Default::default() };
    let clip = |v: f32| coalesce::Params { inner: adam(v), coalesce: None };
    for id in [names::FT_W, names::FT_F, names::L0F_W, names::L2_W] {
        optimiser.set_params_for_weight(id, clip(0.99));
    }
    optimiser.set_params_for_weight(names::L1_W, clip(127.0 / 64.0));
    // fc0 is exported as i8 at scale 128 after adding its factoriser, so the clip applies to the
    // coalesced weight l0/w + l0f/w (|l0f/w| <= 0.99 bounds l0/w alone by 1.98). Separate ±0.99
    // clips would let the sum reach 1.98, which does not fit into an i8.
    let l0f = optimiser.weights().get(names::L0F_W).unwrap().clone();
    let partner = Partner { buf: l0f, rows: STACKS * FC0_OUT, frows: FC0_OUT, max: 0.99 };
    optimiser.set_params_for_weight(names::L0_W, coalesce::Params { inner: adam(1.98), coalesce: Some(partner) });
    debug_assert_eq!(optimiser.weights().get(names::L0_W).unwrap().size(), STACKS * FC0_OUT * HIDDEN);

    if let Some(dir) = &args.resume {
        optimiser.load_from_checkpoint(&format!("{dir}/optimiser_state")).unwrap();
        println!("resumed from {dir}");
    }

    let reader = data::loader(&args.data, args.exclude.as_deref(), args.buffer_mb, args.threads, args.seed, args.filter);
    let mapper = data::mapper(wdl::LinearWDL { start: args.wdl_start, end: args.wdl_end }, TargetParams::default());
    let lr_schedule = lr::Warmup {
        inner: lr::CosineDecayLR { initial_lr: args.lr, final_lr: args.final_lr, final_superbatch: args.superbatches },
        warmup_batches: args.warmup_batches,
    };

    let out_dir = args.out_dir.clone();
    let name = args.name.clone();
    let save_rate = args.save_rate;
    train(
        &mut optimiser,
        TrainingSchedule {
            steps: TrainingSteps {
                batch_size: args.batch_size,
                batches_per_superbatch: args.batches_per_superbatch,
                start_superbatch: args.start_superbatch,
                end_superbatch: args.superbatches,
            },
            lr_schedule: lr_schedule.boxed(),
            log_rate: 128,
            track_grad_norms: false,
        },
        ReadMapLoader::new(reader, mapper, args.threads.min(255) as u8),
        |_, _, _| {},
        |optimiser, step| {
            let sb = step.superbatch();
            if sb.is_multiple_of(save_rate) || sb == step.final_superbatch() {
                let dir = format!("{out_dir}/{name}-{sb}");
                save(optimiser, &dir);
                println!("saved {dir}");
            }
        },
    )
    .unwrap();
}

/// Export a saved checkpoint's float weights to a .nnue file.
pub fn export_checkpoint(checkpoint: &str, out: &str) {
    let defn = arch::definition(Mode::Float, LossParams::default());
    let mut weights = ModelWeights::zeroed(&defn);
    let path = format!("{checkpoint}/optimiser_state/weights.bin");
    weights
        .load_from(std::fs::File::open(&path).unwrap_or_else(|e| panic!("{path}: {e}")))
        .unwrap_or_else(|e| panic!("{path}: {e:?} (is this trainer built with the checkpoint's IRONFANG_L1={HIDDEN}?)"));
    let (bytes, stats) = export::export(&weights);
    std::fs::write(out, bytes).unwrap();
    println!("wrote {out} ({} weights saturated)", stats.saturated);
    for (layer, n, max) in &stats.layers {
        println!("  {layer:6} saturated {n:5}  max |int| {max}");
    }
}
