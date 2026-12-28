// Runs the WebAssembly build (build/wasm) under node through the same entry points the browser
// worker uses: loads the net that net.json names, then runs UCI commands, one per argument. The
// first argument is the build folder (ironfang.js, SIMD128) or one engine's .js in it.
//
//   node tools/wasm/run.mjs build/wasm bench
//   node tools/wasm/run.mjs build/wasm/ironfang-relaxed.js "position startpos" "go depth 12"
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import path from 'node:path';

const target = path.resolve(process.argv[2] ?? 'build/wasm');
const script = target.endsWith('.js') ? target : path.join(target, 'ironfang.js');
const dir = path.dirname(script);
const commands = process.argv.length > 3 ? process.argv.slice(3) : ['bench'];

const require = createRequire(import.meta.url);
const IronfangModule = require(script);
const engine = await IronfangModule({
    print: (line) => console.log(line),
    printErr: (line) => console.error(line),
});

engine._ironfang_init();
const net = JSON.parse(readFileSync(path.join(dir, 'net.json'), 'utf8'));
const bytes = readFileSync(path.join(dir, net.file));
const ptr = engine._malloc(bytes.length);
engine.HEAPU8.set(bytes, ptr);
const name = engine.stringToNewUTF8(net.file);
const loaded = engine._ironfang_load_net(ptr, bytes.length, name);
engine._free(name);
engine._free(ptr);
if (!loaded) {
    console.error(`failed to load ${net.file}`);
    process.exit(1);
}

for (const command of commands) {
    const line = engine.stringToNewUTF8(command);
    const more = engine._ironfang_command(line);
    engine._free(line);
    if (!more) break;
}
