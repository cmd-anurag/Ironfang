// Ironfang as a Web Worker: UCI over postMessage.
//
//   const engine = new Worker('engine/ironfang-worker.js');
//   engine.onmessage = (e) => console.log(e.data);  // one UCI output line per message
//   engine.postMessage('uci');                      // one or more UCI lines per message
//
// The build (./dev wasm -> build/wasm) puts this file next to the two engines, ironfang.js/.wasm (WASM
// SIMD128) and ironfang-relaxed.js/.wasm (relaxed SIMD int8 dot products, faster; used when the
// browser validates relaxed SIMD), net.json and the net file that net.json names: the web net,
// <name>.nnue.br (int8 rows, brotli-compressed; the engine decompresses files ending in .br). The net
// is fetched once, kept in the Cache API under its versioned name (older nets are dropped from it),
// and loaded before the first command runs; commands sent earlier wait in a queue. While it downloads
// the worker reports `info string net <bytes so far> <bytes in all>`, once per percent.
//
// Single-threaded: a `go` runs to its own limit (movetime, depth, nodes or the clock) and returns
// after `bestmove`; commands sent meanwhile wait, so `stop` cannot cut a search short and
// `go infinite` is refused. To abandon a search, terminate the worker and start a new one.

// A module whose one function uses i32x4.relaxed_dot_i8x16_i7x16_add_s, the instruction the relaxed
// engine relies on (assembled with binaryen's wasm-as).
const RELAXED_SIMD_PROBE = new Uint8Array([
    0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 96, 0, 1, 123, 3, 2, 1, 0, 10, 61, 1, 59, 0,
    253, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    253, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    253, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    253, 147, 2, 11,
]);

const NET_CACHE = 'ironfang-nets';
const queue = [];
let engine = null;
let quit = false;

self.onmessage = (event) => {
    for (const line of String(event.data).split('\n')) {
        if (line.trim() !== '') queue.push(line);
    }
    if (engine) drain();
};

function drain() {
    while (engine && !quit && queue.length > 0) {
        const line = engine.stringToNewUTF8(queue.shift());
        quit = engine._ironfang_command(line) === 0;
        engine._free(line);
    }
}

async function fetchNet(url, size) {
    let cache = null;
    try {
        cache = await caches.open(NET_CACHE);  // absent outside secure contexts: fetch every time
    } catch (_) {}
    const kept = cache ? await cache.match(url) : undefined;
    if (kept) return new Uint8Array(await kept.arrayBuffer());
    const response = await fetch(url);
    if (!response.ok) throw new Error(`${url}: HTTP ${response.status}`);
    // Read it all before caching: Chrome's Cache.put fails on a streamed clone of a response this
    // large. The cache only saves the next download, so a failure there must not stop the engine.
    const bytes = await download(response, size);
    if (cache) {
        try {
            await cache.put(url, new Response(bytes));
            for (const request of await cache.keys()) {
                if (request.url !== new URL(url, self.location.href).href) await cache.delete(request);
            }
        } catch (_) {}
    }
    return bytes;
}

// `size` comes from net.json: a host may leave Content-Length out. Another size means a broken download
// or a host that decompressed the net on the way (Content-Encoding), which the engine could not read.
async function download(response, size) {
    const bytes = new Uint8Array(size);
    const reader = response.body.getReader();
    let got = 0;
    let percent = -1;
    for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        if (got + value.length > size) throw new Error(`the net is larger than the ${size} bytes net.json gives`);
        bytes.set(value, got);
        got += value.length;
        const now = Math.floor((100 * got) / size);
        if (now !== percent) postMessage(`info string net ${got} ${size}`);
        percent = now;
    }
    if (got !== size) throw new Error(`the net stopped at ${got} of ${size} bytes`);
    return bytes;
}

async function instantiate(script) {
    importScripts(script);  // defines IronfangModule
    return IronfangModule({
        print: (line) => postMessage(line),
        printErr: (line) => postMessage(`info string ${line}`),
    });
}

async function start() {
    let module = null;
    let variant = 'simd128';
    if (WebAssembly.validate(RELAXED_SIMD_PROBE)) {
        try {
            module = await instantiate('ironfang-relaxed.js');
            variant = 'relaxed-simd';
        } catch (_) {}
    }
    if (!module) module = await instantiate('ironfang.js');
    postMessage(`info string Ironfang WebAssembly, ${variant}`);
    module._ironfang_init();

    const net = await (await fetch('net.json')).json();
    const bytes = await fetchNet(net.file, net.bytes);
    const ptr = module._malloc(bytes.length);
    module.HEAPU8.set(bytes, ptr);
    const name = module.stringToNewUTF8(net.file);
    const loaded = module._ironfang_load_net(ptr, bytes.length, name);
    module._free(name);
    module._free(ptr);
    if (!loaded) {
        try { await caches.delete(NET_CACHE); } catch (_) {}  // the next try downloads it again
        throw new Error(`${net.file} did not load`);
    }

    engine = module;
    drain();
}

start().catch((error) => postMessage(`info string engine failed to start: ${error.message}`));
