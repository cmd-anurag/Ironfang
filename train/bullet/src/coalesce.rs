//! AdamW with an optional coalesced clip: after each step, a weight that the exporter adds to a
//! shared factoriser is clamped so that the coalesced value `w + f` stays inside [-max, max].
//! This is what nnue-pytorch does for its factorised layers. Clipping `w` and `f` separately to
//! ±max lets their sum reach 2·max, which the i8 export then saturates.
//!
//! Layout (bullet is column-major): `w` is (rows x cols), `f` is (frows x cols) with `rows` a
//! multiple of `frows`, and element (r, c) of `w` is coalesced with element (r % frows, c) of `f`.
//!
//! `f` is updated after `w` within a step (bullet updates weights in id order and the factoriser
//! ids sort after their main weight), so the bound lags by one step of `f`: keep `max` a few
//! learning rates below the export limit.

use std::{collections::BTreeMap, fmt, sync::Arc};

use bullet_compiler::tensor::{DType, TType};
use bullet_gpu::{
    buffer::Buffer,
    kernel::CompiledKernel,
    pointwise::PointwiseBuilder,
    runtime::{Device, Gpu, Stream},
};
use bullet_trainer::optimiser::{
    OptimiserState, OptimiserUpdateSync,
    adam::{AdamW, AdamWParams},
};

pub struct Partner<G: Gpu> {
    /// The factoriser weight `f`.
    pub buf: Arc<Buffer<G>>,
    pub rows: usize,
    pub frows: usize,
    pub max: f32,
}

impl<G: Gpu> Clone for Partner<G> {
    fn clone(&self) -> Self {
        Self { buf: self.buf.clone(), rows: self.rows, frows: self.frows, max: self.max }
    }
}

impl<G: Gpu> fmt::Debug for Partner<G> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Partner {{ rows: {}, frows: {}, max: {} }}", self.rows, self.frows, self.max)
    }
}

pub struct Params<G: Gpu> {
    pub inner: AdamWParams,
    pub coalesce: Option<Partner<G>>,
}

// Manual impls: derives would require `G: Clone + Debug`.
impl<G: Gpu> Clone for Params<G> {
    fn clone(&self) -> Self {
        Self { inner: self.inner, coalesce: self.coalesce.clone() }
    }
}

impl<G: Gpu> fmt::Debug for Params<G> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Params {{ inner: {:?}, coalesce: {:?} }}", self.inner, self.coalesce)
    }
}

impl<G: Gpu> Default for Params<G> {
    fn default() -> Self {
        Self { inner: AdamWParams::default(), coalesce: None }
    }
}

pub struct CoalescedAdamW<G: Gpu> {
    inner: AdamW<G>,
    device: Arc<Device<G>>,
    size: usize,
    clip: Option<(CompiledKernel<G>, Arc<Buffer<G>>)>,
}

fn build_clip<G: Gpu>(size: usize, p: &Partner<G>, device: &Arc<Device<G>>) -> Result<CompiledKernel<G>, G::Error> {
    let fsize = p.buf.size();
    assert!(p.rows > 0 && p.rows % p.frows == 0, "rows {} not a multiple of frows {}", p.rows, p.frows);
    assert_eq!(size / p.rows, fsize / p.frows, "column count mismatch");
    let (rows, frows) = (i32::try_from(p.rows).unwrap(), i32::try_from(p.frows).unwrap());

    let builder = PointwiseBuilder::new(size);
    let f_buf = builder.new_buffer(TType::new(fsize, DType::F32));
    let w_buf = builder.new_buffer(TType::new(size, DType::F32));
    let tid = builder.tid();
    let fidx = tid.div(rows) * frows + tid.rem(frows);
    let f = f_buf.read(fidx, 0);
    let w = w_buf.read(tid, 0).min(p.max - f).max((-p.max) - f);
    w_buf.write(tid, w);

    let src = unsafe { builder.inner().lower("coalesced_clip".to_string(), device.props()) }.unwrap();
    src.compile(device.clone())
}

impl<G: Gpu> OptimiserState<G> for CoalescedAdamW<G> {
    type Params = Params<G>;

    fn new(device: &Arc<Device<G>>, size: usize, params: Self::Params) -> Result<Self, G::Error> {
        let clip = match &params.coalesce {
            Some(p) => Some((build_clip(size, p, device)?, p.buf.clone())),
            None => None,
        };
        Ok(Self {
            inner: <AdamW<G> as OptimiserState<G>>::new(device, size, params.inner)?,
            device: device.clone(), size, clip })
    }

    fn update<'a>(
        &'a mut self,
        stream: &Arc<Stream<G>>,
        weights: Arc<Buffer<G>>,
        grads: Arc<Buffer<G>>,
        gradient_factor: Arc<Buffer<G>>,
        learning_rate: Arc<Buffer<G>>,
    ) -> Result<OptimiserUpdateSync<'a, G>, G::Error> {
        let mut sync = self.inner.update(stream, weights.clone(), grads, gradient_factor, learning_rate)?;
        if let Some((op, partner)) = &self.clip {
            sync.push_kernel(op.execute(stream.clone(), vec![partner.clone()], vec![weights])?);
        }
        Ok(sync)
    }

    fn reset(&mut self) -> Result<(), G::Error> {
        self.inner.reset()
    }

    fn set_params(&mut self, params: Self::Params) -> Result<(), G::Error> {
        self.inner.set_params(params.inner)?;
        self.clip = match &params.coalesce {
            Some(p) => Some((build_clip(self.size, p, &self.device)?, p.buf.clone())),
            None => None,
        };
        Ok(())
    }

    fn load_from_checkpoint(map: &mut BTreeMap<String, &mut Self>, path: &str) -> Result<(), G::Error> {
        let mut map = map.iter_mut().map(|(id, s)| (id.clone(), &mut s.inner)).collect();
        AdamW::load_from_checkpoint(&mut map, path)
    }

    fn write_to_checkpoint(map: &BTreeMap<String, &Self>, path: &str) -> Result<(), G::Error> {
        let map = map.iter().map(|(id, s)| (id.clone(), &s.inner)).collect();
        AdamW::write_to_checkpoint(&map, path)
    }
}
