// Drives the real Web Worker (build/wasm/ironfang-worker.js) in a headless browser: serves the engine
// folder on 127.0.0.1, opens a test page that sends UCI lines through postMessage, and prints every
// line the worker sends back, then whether the net is in the Cache API.
//
//   node tools/wasm/browser_test.mjs [build/wasm] [chrome|firefox] ["uci line" ...]
//
// Default lines: uci, isready, bench, position startpos moves e2e4, go depth 12. The page reports
// when `bestmove` follows the last command; the test fails after 180 s.
import { createServer } from 'node:http';
import { spawn } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';

const dir = path.resolve(process.argv[2] ?? 'build/wasm');
const browser = process.argv[3] ?? 'chrome';
const commands = process.argv.length > 4 ? process.argv.slice(4)
    : ['uci', 'isready', 'bench', 'position startpos moves e2e4', 'go depth 12'];

const page = `<!DOCTYPE html><meta charset="utf-8"><title>ironfang worker test</title><script>
const commands = ${JSON.stringify(commands)};
const lines = [];
const t0 = performance.now();
const goes = commands.filter((c) => c.startsWith('go') || c.startsWith('bench')).length;
let done = 0;
const worker = new Worker('/engine/ironfang-worker.js');
worker.onmessage = async (event) => {
    lines.push(event.data);
    fetch('/line', { method: 'POST', body: event.data });  // streamed, so a timeout still shows progress
    if (event.data.startsWith('bestmove') || event.data.startsWith('Bench:')) done++;
    if (done === goes) {
        const keys = await (await caches.open('ironfang-nets')).keys();
        lines.push('cache: ' + keys.map((k) => k.url.split('/').pop()).join(', '));
        lines.push('elapsed ms: ' + Math.round(performance.now() - t0));
        fetch('/result', { method: 'POST', body: lines.join('\\n') });
    }
};
worker.onerror = (event) => fetch('/line', { method: 'POST', body: 'worker error: ' + event.message });
worker.postMessage(commands.join('\\n'));
</script>`;

const types = { '.js': 'text/javascript', '.wasm': 'application/wasm', '.json': 'application/json' };
let browserProcess = null;
const profile = mkdtempSync(path.join(tmpdir(), 'ironfang-browser-'));

function finish(code) {
    if (browserProcess) browserProcess.kill('SIGTERM');
    server.close();
    setTimeout(() => {
        rmSync(profile, { recursive: true, force: true });
        process.exit(code);
    }, 500);
}

const started = Date.now();
const server = createServer((req, res) => {
    if (req.method === 'POST' && req.url === '/line') {
        let body = '';
        req.on('data', (chunk) => (body += chunk));
        req.on('end', () => {
            res.end();
            console.error(`[${((Date.now() - started) / 1000).toFixed(1)} s] ${body}`);
        });
        return;
    }
    if (req.method === 'POST' && req.url === '/result') {
        let body = '';
        req.on('data', (chunk) => (body += chunk));
        req.on('end', () => {
            res.end();
            console.log(body);
            finish(0);
        });
        return;
    }
    if (req.url === '/' || req.url === '/test.html') {
        res.writeHead(200, { 'Content-Type': 'text/html' });
        res.end(page);
        return;
    }
    console.error(`[${((Date.now() - started) / 1000).toFixed(1)} s] GET ${req.url}`);
    const name = req.url.startsWith('/engine/') ? path.basename(req.url.slice('/engine/'.length)) : '';
    const file = path.join(dir, name);
    if (!name || !existsSync(file)) {
        res.writeHead(404);
        res.end();
        return;
    }
    res.writeHead(200, { 'Content-Type': types[path.extname(file)] ?? 'application/octet-stream' });
    res.end(readFileSync(file));
});

server.listen(0, '127.0.0.1', () => {
    const url = `http://127.0.0.1:${server.address().port}/test.html`;
    const args = browser === 'firefox'
        ? ['--headless', '--no-remote', '--profile', profile, url]
        : ['--headless=new', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
           // no system keyring: a fresh profile would ask KDE Wallet to create one, and Chrome waits for it
           '--password-store=basic', `--user-data-dir=${profile}`, url];
    // Chrome's binary, not the google-chrome-stable launcher: the launcher adds the user's
    // ~/.config/chrome-flags.conf (e.g. a keyring password store, whose wallet prompt blocks a test run).
    const chrome = existsSync('/opt/google/chrome/google-chrome') ? '/opt/google/chrome/google-chrome' : 'google-chrome-stable';
    browserProcess = spawn(browser === 'firefox' ? 'firefox' : chrome, args,
        { stdio: process.env.BROWSER_LOG ? 'inherit' : 'ignore' });  // BROWSER_LOG=1: the browser's own output
});

setTimeout(() => {
    console.error('browser test: no result within 180 s');
    finish(1);
}, 180000);
