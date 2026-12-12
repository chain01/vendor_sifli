// SPDX-License-Identifier: Apache-2.0
// Run with node sf57_qa_bench.mjs. No board, network or QuickApp SDK required.
import assert from "node:assert/strict";
import {readFileSync} from "node:fs";
import {runInNewContext} from "node:vm";

const root = new URL("../../../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/" +
    "quickapp/com.example.sf57.bench/", import.meta.url);
const read = file => readFileSync(new URL(file, root), "utf8");
const manifest = JSON.parse(read("manifest.json"));
assert.equal(manifest.package, "com.example.sf57.bench");
assert.equal(manifest.config.designWidth, 390);
assert.deepEqual(manifest.permissions, [{name: "hapjs.permission.INTERNET"}]);
const declared = new Set(manifest.features.map(item => item.name));

function load(file, global, hook = "") {
    // Attach a test-only export *inside* the module factory. This exercises
    // the page's actual loader, timer API and clock wrapper without starting UI.
    const source = read(file).replace("export default", "");
    const end = source.lastIndexOf("}");
    const factory = runInNewContext("(" + source.slice(0, end) + hook +
        source.slice(end) + ")", {}, {filename: file});
    const out = {};
    factory(global, global, global, out, {});
    return out;
}
const app = load("app.js", {}).default;
assert.deepEqual(JSON.parse(JSON.stringify(app.manifest)), manifest);
const entry = manifest.router.entry;
const page = entry + "/" + manifest.router.pages[entry].component + ".js";

async function exercise(mode) {
    const timers = new Set(), io = new Map(), files = new Map(), keys = new Map();
    const progress = [], loaded = new Set(), violations = [];
    let ticks = 0, calls = 0;
    // The benchmark catches native failures. Record policy violations outside
    // those callbacks so a caught exception cannot make a broken test pass.
    const forbidden = () => violations.push("unexpected side effect");
    function call(op) {
        return args => {
            // A 21-read group cycles through elapsed times 2..22 us, including
            // one clock tick. Median and nearest-rank P95 must be 12 and 21.
            ticks += (calls % 21) + 1;
            ++calls;
            const data = op(args);
            queueMicrotask(() => {
                assert.equal(timers.size, 1);
                args.success(data);
                args.complete();
            });
        };
    }
    const modules = {
        bench: {now: () => ++ticks},
        app: {getInfo: () => ({packageName: manifest.package})},
        router: {getLength: () => 1, getState: () => ({path: "/" + entry})},
        configuration: {getLocale: () => ({language: "zh", countryOrRegion: "CN"})},
        device: {
            getInfo: call(() => ({screenWidth: 390, screenHeight: 450, screenShape: "rect"})),
            getAvailableStorage: call(() => ({availableStorage: 4194000})),
            getTotalStorage: call(() => ({totalStorage: 4194304}))
        },
        brightness: {
            getValue: call(() => ({value: 255})), getMode: call(() => ({mode: 0})),
            setValue: forbidden
        },
        audio: {volume: 0.5, src: "", play: forbidden},
        record: {start: forbidden},
        prompt: {showToast: forbidden},
        exchange: {
            set: call(({key, value}) => io.set(key, value)),
            get: call(({key}) => ({value: io.get(key)})),
            remove: call(({key}) => io.delete(key))
        },
        file: {
            readText: call(({uri}) => ({text: uri === "/manifest.json" ?
                JSON.stringify(manifest) : files.get(uri)})),
            writeText: call(({uri, text}) => {
                if (uri !== "internal://files/sf57-bench.txt") forbidden();
                files.set(uri, text);
            }),
            access: call(({uri}) => assert(files.has(uri))),
            get: call(({uri}) => ({uri, length: Buffer.byteLength(files.get(uri)), type: "file"})),
            delete: call(({uri}) => files.delete(uri))
        },
        storage: {
            set: call(({key, value}) => keys.set(key, value)),
            get: call(a => keys.get(a.key) ?? a.default),
            get_sync: call(a => keys.get(a.key) ?? a.default),
            key: call(({index}) => Array.from(keys.keys())[index]),
            get length() { return keys.size; },
            delete: call(({key}) => keys.delete(key))
        },
        fetch: {fetch: call(({method, url}) => {
            if (method !== "GET" || url !== "http://127.0.0.1:18080/sf57") forbidden();
            return {code: 200, data: "SF57_OK"};
        })}
    };
    if (mode === "faults") {
        modules.router.getLength = () => { throw new Error("PRIVATE"); };
        modules.file.readText = () => {}; // no callback
        modules.exchange.get = a => a.fail("PRIVATE", 403);
        modules.storage.set = a => {
            keys.set(a.key, a.value); // ambiguous commit: still needs cleanup
            a.fail("PRIVATE", 500);
        };
        modules.brightness.getMode = call(() => ({mode: 1}));
        delete modules.fetch.fetch;
    } else if (mode === "missing") {
        delete modules.file.delete;
        delete modules.storage.delete;
        delete modules.exchange.remove;
    }
    const global = {
        $app_require$(name) {
            const feature = name.replace(/^@app-module\//, "");
            loaded.add(feature);
            const mod = modules[feature.replace(/^system\./, "")];
            if (!mod) throw new Error("PRIVATE");
            return {default: mod};
        },
        setTimeout(cb, ms) {
            if (timers.size || !(ms > 0)) violations.push("overlap or invalid timeout");
            // A microtask completes before an immediate, so no real delay or
            // clock races are needed to simulate a missing native callback.
            const timer = setImmediate(() => {
                timers.delete(timer);
                cb();
            });
            timers.add(timer);
            return timer;
        },
        clearTimeout(id) {
            timers.delete(id);
            clearImmediate(id);
        }
    };
    const {runApis} = load(page, global, '\nclock = feature("bench"); $app_exports$.runApis = runApis;\n');
    const results = await runApis((done, total) => {
        progress.push([done, total]);
        if (mode === "faults" && done === 13) throw Error("detached");
    });
    assert.deepEqual(violations, []);
    assert.deepEqual(loaded, declared);
    assert.equal(timers.size + io.size + files.size + keys.size, 0);
    assert.equal(results.length, 33);
    const rows = Object.fromEntries(results.map(row => [row.name, row]));
    assert.equal(Object.keys(rows).length, results.length);
    assert(!JSON.stringify(results).includes("PRIVATE"));
    assert.equal(rows["battery.getStatus"].state, "missing");
    for (const name of ["brightness.setValue", "prompt.showToast", "record.start", "audio.play"])
        assert.equal(rows[name].state, "skip", name);
    for (const row of results) {
        if (row.state === "ok") {
            assert(row.n > 0 && Number.isInteger(row.us) && row.p95 >= row.us, row.name);
        } else {
            assert.equal(row.us, null, row.name);
            assert.equal(row.p95, null, row.name);
        }
    }
    if (mode === "ok") {
        assert.equal(results.filter(row => row.state === "ok").length, 28);
        assert.deepEqual(progress, Array.from({length: 33}, (_, i) => [i + 1, 33]));
        assert.equal(rows["storage.get"].us, 12);
        assert.equal(rows["storage.get"].p95, 21);
        for (const name of ["file.writeText", "file.delete", "storage.set", "storage.delete"])
            assert.equal(rows[name].n, 1, name);
    } else if (mode === "faults") {
        assert.equal(rows["router.getLength"].detail, "exception");
        assert.equal(rows["file.readText"].detail, "timeout");
        assert.equal(rows["exchange.get"].detail, "E403");
        assert.equal(rows["storage.set"].detail, "E500");
        assert.equal(rows["storage.get"].state, "skip");
        assert.equal(rows["storage.delete"].state, "ok");
        assert.equal(rows["brightness.getMode"].detail, "invalid");
        assert.equal(rows["fetch.fetch"].state, "missing");
        assert.equal(progress.length, 13);
    } else {
        for (const name of ["storage.set", "file.writeText", "exchange.set"])
            assert.equal(rows[name].state, "skip", name);
    }
    console.log("PASS", mode, results.length, "QuickApp benchmark API cases");
}

for (const mode of ["ok", "faults", "missing"]) await exercise(mode);
