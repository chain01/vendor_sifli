// SPDX-License-Identifier: Apache-2.0
// SF57 LCD, unpacked QuickApp. All measurements are taken on this device.
export default function(global, globalThis, window, $app_exports$, $app_evaluate$) {
    const load = global.$app_require$ || $app_require$;
    function feature(name) {
        const mod = load("@app-module/system." + name);
        return mod.default || mod;
    }
    let clock;
    const nowUs = () => clock.now();
    const sleep = ms => new Promise(resolve => global.setTimeout(resolve, ms));
    const path = "internal://files/latest.json";
    const cases = ["text", "div", "progress", "slider", "switch", "button", "qrcode",
                   "rebuild", "reuse"];
    const titles = ["文本", "色块", "进度条", "滑块", "开关", "按钮", "二维码", "整卡重建", "局部更新"];
    const runs = 20;
    let api = [], controls = [], active = false;
    function notify(value) {
        feature("exchange").set({key: "sf57bench", scope: "global", value,
            success() {}, fail() {}, complete() {}});
    }
    function fileOp(method, args) {
        return new Promise((resolve, reject) => {
            const timer = global.setTimeout(() => reject("report timeout"), 4000);
            const finish = fn => result => { global.clearTimeout(timer); fn(result); };
            feature("file")[method](Object.assign({}, args, {uri: path,
                success: finish(resolve), fail: finish(reject), complete() {}}));
        });
    }
    // Runs only in com.example.sf57.bench. Measure the call up to its
    // return / first callback. Validation, sorting and UI updates are outside
    // the timestamps. No device identifiers or payloads leave this function.
    async function runApis(progress) {
        const pkg = "com.example.sf57.bench";
        const key = "sf57.bench.sample";
        const uri = "internal://files/sf57-bench.txt";
        const value = "SF57 测试"; // 11 UTF-8 bytes
        const kv = {key: "sf57benchtmp", scope: "global"};
        const modules = {};
        const results = [];
        const tests = [];
        const passed = {};
        const cleanup = {"exchange.set": "remove", "file.writeText": "delete", "storage.set": "delete"};
        const attempted = {};
        const reads = 21;
        function add(name, args, check, count = reads, needs = "") {
            tests.push({name, args, check, count, needs});
        }
        // null means a synchronous method, "prop" a property. For mutating
        // flash operations run only one sample; read-back is tested separately.
        add("app.getInfo", null, x => x.packageName === pkg);
        add("router.getLength", null, n => Number.isInteger(n) && n >= 1);
        add("router.getState", null, x => typeof x.path === "string" && x.path.length > 0);
        add("configuration.getLocale", null, x => x.language === "zh" && x.countryOrRegion === "CN");
        add("device.getInfo", {}, x => x.screenWidth === 390 && x.screenHeight === 450 &&
            x.screenShape === "rect", 5);
        add("device.getTotalStorage", {}, x => x.totalStorage === 4194304, 5);
        add("device.getAvailableStorage", {}, x => x.availableStorage > 0 && x.availableStorage <= 4194304, 5);
        add("brightness.getValue", {}, x => Number.isInteger(x.value) && x.value >= 0 && x.value <= 255, 5);
        add("brightness.getMode", {}, x => x.mode === 0, 5);
        add("audio.volume", "prop", x => Number.isFinite(x) && x >= 0 && x <= 1);
        add("audio.src", "prop", x => typeof x === "string");
        add("exchange.set", Object.assign({value: "SF57"}, kv), null, 1);
        add("exchange.get", kv, x => x.value === "SF57", 5, "exchange.set");
        add("exchange.remove", kv, null, 1, "exchange.set");
        add("file.readText/rom", {uri: "/manifest.json"}, x => JSON.parse(x.text).package === pkg);
        add("file.writeText", {uri, text: value}, null, 1);
        add("file.readText", {uri}, x => x.text === value, reads, "file.writeText");
        add("file.access", {uri}, null, reads, "file.writeText");
        add("file.get", {uri}, x => x.type === "file" && x.uri === uri && x.length === 11,
            5, "file.writeText");
        add("file.delete", {uri}, null, 1, "file.writeText");
        add("storage.set", {key, value}, null, 1);
        add("storage.get", {key, default: "none"}, x => x === value, reads, "storage.set");
        add("storage.get_sync", {key, default: "none"}, x => x === value, reads, "storage.set");
        add("storage.length", "prop", x => x === 1, reads, "storage.set");
        add("storage.key", {index: 0}, x => x === key, 5, "storage.set");
        add("storage.delete", {key}, null, 1, "storage.set");
        add("storage.get/default", {key, default: "none"}, x => x === "none", 5, "storage.delete");
        add("fetch.fetch", {url: "http://127.0.0.1:18080/sf57", method: "GET",
            responseType: "text", timeout: 1200}, x => x.code === 200 && x.data === "SF57_OK", 5);
        add("battery.getStatus", {}, x => typeof x.charging === "boolean" &&
            Number.isFinite(x.level) && x.level >= 0 && x.level <= 1, 5);
        // A symbol alone is not evidence of a working API. These operations
        // would affect the display, the speaker or the microphone.
        add("brightness.setValue", "亮度写入", null, 0);
        add("prompt.showToast", "弹出提示", null, 0);
        add("audio.play", "扬声器", null, 0);
        add("record.start", "麦克风", null, 0);

        function timedCall(mod, method, args) {
            return new Promise((resolve, reject) => {
                let start;
                const timer = global.setTimeout(() => reject("timeout"), 1600);
                const options = Object.assign({}, args, {
                    success(data) {
                        const us = nowUs() - start;
                        global.clearTimeout(timer);
                        resolve({us, data});
                    },
                    fail(message, code) {
                        global.clearTimeout(timer);
                        reject(Number.isInteger(code) ? "E" + code : "callback");
                    },
                    complete() {}
                });
                try {
                    start = nowUs();
                    mod[method](options);
                } catch (e) {
                    global.clearTimeout(timer);
                    reject("exception");
                }
            });
        }
        async function measure(test) {
            const {name, args, count, needs, check} = test;
            const row = {name, state: "missing", us: null, p95: null, n: 0, detail: "模块不可用"};
            const parts = name.split(".");
            const method = parts[1].split("/")[0];
            const id = parts[0];
            if (!(id in modules)) {
                try { modules[id] = feature(id); }
                catch (e) { modules[id] = null; }
            }
            const mod = modules[id];
            if (!mod) return row;
            row.detail = "接口不可用";
            try {
                if (args === "prop" ? typeof mod[method] === "undefined" : typeof mod[method] !== "function")
                    return row;
                // Don't write if the corresponding cleanup API is absent.
                // After an ambiguous write failure still attempt cleanup.
                if (cleanup[name] && typeof mod[cleanup[name]] !== "function") {
                    row.state = "skip";
                    row.detail = "缺少清理接口";
                    return row;
                }
                const cleaning = needs && cleanup[needs] === method;
                if (!count || (needs && !(cleaning ? attempted[needs] : passed[needs]))) {
                    row.state = "skip";
                    row.detail = count ? "依赖未通过" : args;
                    return row;
                }
                const samples = [];
                attempted[name] = true;
                for (let i = 0; i < count; ++i) {
                    let data, us;
                    if (args === null || args === "prop") {
                        const start = nowUs();
                        data = args === null ? mod[method]() : mod[method];
                        us = nowUs() - start;
                    } else {
                        const sample = await timedCall(mod, method, args);
                        us = sample.us;
                        data = sample.data;
                    }
                    if (!Number.isFinite(us) || us < 0) throw "clock";
                    if (check && !check(data)) throw "invalid";
                    samples.push(us);
                    row.n++;
                }
                samples.sort((a, b) => a - b);
                row.us = Math.round(samples[Math.floor(count / 2)]);
                row.p95 = Math.round(samples[Math.ceil(0.95 * count) - 1]);
                row.state = "ok";
                row.detail = "";
                passed[name] = true;
            } catch (e) {
                row.state = "fail";
                row.detail = typeof e === "string" && /^(timeout|exception|clock|invalid|callback|E-?\d+)$/.test(e)
                    ? e.slice(0, 12) : "exception";
            }
            return row;
        }
        for (const test of tests) {
            results.push(await measure(test));
            // A detached view should not prevent cleanup of a test write.
            if (progress) {
                try { progress(results.length, tests.length); }
                catch (e) { progress = null; }
            }
        }
        return results;
    }
    // The LCD worker may still be sending the last tile when LVGL returns.
    // Read the timestamp captured at completion, never the sampling timer.
    function snapshot() {
        const fields = clock.snapshot().split(",").map(Number);
        if (fields.length !== 10 || fields.some(x => !Number.isFinite(x))) throw "probe";
        return {last: fields[0], tiles: fields[1], px: fields[2], lcd: fields[3],
            frames: fields[4], draw: fields[5], gpu: fields[6], faults: fields[7],
            errors: fields[8], direct: fields[9]};
    }
    const delta = (a, b) => (b - a) >>> 0;
    function percentile(values, p) {
        const sorted = values.slice().sort((a, b) => a - b);
        const mid = Math.floor(sorted.length / 2);
        return p === 50 && !(sorted.length % 2)
            ? Math.round((sorted[mid - 1] + sorted[mid]) / 2)
            : sorted[Math.ceil(p * sorted.length / 100) - 1];
    }
    async function settled() {
        let cur = snapshot();
        for (let i = 0; i < 15; i++) {
            await sleep(28);
            const next = snapshot();
            if (next.tiles === cur.tiles && next.frames === cur.frames) return next;
            cur = next;
        }
        throw "busy";
    }
    async function exercise(page, id) {
        const name = cases[id];
        const samples = [];
        const row = {name, state: "fail", n: 0, samples, states: []};
        page.high = false;
        page.which = id;
        page.note = (id + 1) + " / " + cases.length + "    " + titles[id];
        await sleep(120);
        try {
            let prev = await settled();
            for (let i = -2; i < runs; ++i) {
                // Vary the launch phase. Exclude both warm-up updates.
                await sleep(((i + 2) * 7) % 17 + 1);
                const start = nowUs();
                page.high = !page.high;
                const js = nowUs() - start;
                await sleep(48);
                const cur = await settled();
                const us = cur.last - start;
                if (cur.faults !== prev.faults || cur.errors !== prev.errors) throw "driver";
                if (cur.tiles === prev.tiles || cur.frames === prev.frames ||
                    us <= 0 || us > 600000 || js < 0) throw "no-frame";
                // Check alternating pixel states outside the measured window.
                const hash = clock.fingerprint();
                if (hash < 0) throw "readback";
                if (i < 0) row.states.push(hash);
                if (i === -1 && hash === row.states[0]) throw "unchanged";
                if (i >= 0 && hash !== row.states[i % 2]) throw "unstable";
                if (i >= 0) {
                    // Columns match the report's fields array. Keep raw measurements.
                    samples.push([us, js, delta(prev.draw, cur.draw), delta(prev.lcd, cur.lcd),
                        delta(prev.px, cur.px), delta(prev.tiles, cur.tiles),
                        delta(prev.frames, cur.frames), delta(prev.gpu, cur.gpu),
                        delta(prev.direct, cur.direct)]);
                }
                prev = cur;
            }
            const values = col => samples.map(r => r[col]);
            row.us = percentile(values(0), 50);
            row.p95 = percentile(values(0), 95);
            row.js = percentile(values(1), 50);
            row.draw = percentile(values(2), 50);
            row.lcd = percentile(values(3), 50);
            row.px = percentile(values(4), 50);
            row.state = "ok";
        } catch (e) {
            row.detail = typeof e === "string" ? e : "exception";
        }
        row.n = samples.length;
        return row;
    }

    function fmt(us) {
        if (us == null) return "—";
        return us < 1000 ? us + " μs" : (us / 1000).toFixed(1) + " ms";
    }
    function compare(key) {
        const a = controls[cases.indexOf("rebuild")], b = controls[cases.indexOf("reuse")];
        if (!a || !b || a.state !== "ok" || b.state !== "ok" || !a[key]) return "—";
        if (a.states.join() !== b.states.join()) return "画面不同";
        const change = (b[key] / a[key] - 1) * 100;
        return (change > 0 ? "+" : "") + change.toFixed(1) + "%";
    }
    function scores(page) {
        page.apiScore = api.filter(row => row.state === "ok").length + " / " + api.length;
        page.drawScore = controls.filter(row => row.state === "ok").length + " / " + cases.length;
        page.improve = compare("us");
        page.info = "局部更新    刷新像素 " + compare("px");
        const count = key => api.filter(item => item.state === key).length;
        page.counts = count("fail") + " 失败    " + count("missing") + " 缺失    " + count("skip") + " 跳过";
        page.done = true;
    }
    let initialized = false;
    async function restore(page) {
        if (initialized) return;
        initialized = true;
        try {
            await fileOp("access", {});
            const saved = JSON.parse((await fileOp("readText", {})).text);
            if (active || page.done || saved.version !== 2 || saved.runs !== runs ||
                !Array.isArray(saved.api) || !Array.isArray(saved.controls) ||
                saved.controls.length !== cases.length || saved.api.length !== 33 ||
                !saved.controls.every((r, i) => r.name === cases[i] && Array.isArray(r.states)) ||
                !saved.api.every(r => typeof r.name === "string" && stateLabel[r.state])) return;
            api = saved.api;
            controls = saved.controls;
            scores(page);
        } catch (e) { /* First boot, no saved benchmark yet. */ }
    }

    async function run(page) {
        if (active) return;
        active = true;
        page.done = false;
        page.apiScore = page.drawScore = page.improve = "—";
        api = [];
        controls = [];
        page.which = -1;
        page.note = "读取接口";
        page.tab = 3;
        try {
            notify("START");
            clock = feature("bench");
            const cost = [];
            for (let i = 0; i < 31; i++) {
                const start = nowUs();
                cost.push(nowUs() - start);
            }
            const overhead = percentile(cost, 50);
            await sleep(180);
            api = await runApis((n, total) => {
                if (n % 5 === 0 || n === total) page.note = "接口    " + n + " / " + total;
            });
            notify("DRAW");
            for (let i = 0; i < cases.length; ++i) controls.push(await exercise(page, i));
            page.which = -1;
            page.note = "保存报告";
            const data = {version: 2, clock: "monotonic-us", overhead, runs,
                fields: ["us", "js", "draw", "lcd", "px", "tiles", "frames", "gpu", "direct"],
                api, controls};
            scores(page);
            try {
                await fileOp("writeText", {text: JSON.stringify(data)});
                notify("DONE");
            } catch (e) {
                page.info = "报告未保存，结果仍可查看";
                notify("FAIL report");
            }
        } catch (e) {
            page.info = "未完成  " + (typeof e === "string" ? e : e.name);
            notify("FAIL " + page.info);
        } finally {
            page.tab = 0;
            active = false;
        }
    }
    const bg = "#101621", card = "#1B2636", line = "#2A3A50", white = "#F5F9FF";
    const muted = "#A3B6CB", mint = "#64EDC1", violet = "#B3A5FF", amber = "#FFBF78";
    const stateLabel = {ok: "通过", skip: "跳过", fail: "失败", missing: "缺失"};
    const stateColor = {ok: mint, skip: muted, fail: "#FF918F", missing: amber};

    $app_exports$.entry = function(exports) {
        exports.default = {
            data: {
                tab: 0, index: 0, which: -1, high: false, done: false, note: "", counts: "",
                apiScore: "—", drawScore: "—", improve: "—", info: "同一张卡片，比较两种刷新方式",
                value: 65, enabled: true, taps: 0, hint: "拖动滑块，观察进度条"
            },
            style: [],
            onShow() { restore(this); },
            template(vm) {
                const p = vm || this;
                const center = {alignItems: "center", justifyContent: "center"};
                const px = x => typeof x === "number" ? x + "px" : x;
                function el(tag, opts, children) {
                    return aiot.__ce__(tag, {__vm__: p, __opts__: opts}, children || []);
                }
                function when(test, draw) {
                    return aiot.__ci__({__vm__: p, __opts__: {shown: test}}, () => [draw()]);
                }
                function text(value, size, color, style) {
                    return el("text", {value, style: Object.assign({
                        fontSize: px(size), color: color || white
                    }, style || {})});
                }
                function box(style, children, click) {
                    const opts = {style};
                    if (click) opts.events = {click};
                    return el("div", opts, children);
                }
                function row(w, h, kids, style, click) {
                    return box(Object.assign({width: px(w), height: px(h),
                        flexDirection: "row", alignItems: "center", justifyContent: "space-between"},
                        style || {}), kids, click);
                }
                function col(w, h, kids, style) {
                    return box(Object.assign({width: px(w), height: px(h), flexDirection: "column",
                        alignItems: "center", justifyContent: "center"}, style || {}), kids);
                }
                function button(label, width, height, click, fill, ink) {
                    return row(width, height, [text(label, 21, ink || white)], {
                        backgroundColor: fill || line, borderRadius: "16px", justifyContent: "center"
                    }, click);
                }
                function header() {
                    const logo = row(30, 26, [11, 22, 16, 26].map(h => box({
                        width: "5px", height: px(h), backgroundColor: mint, borderRadius: "3px"
                    }, [])));
                    return row(328, 55, [row(175, 44, [logo, text("性能实验室", 25)]),
                        text("SF57   /   LCD", 17, muted)]);
                }
                function tabbar() {
                    return row(350, 51, ["总览", "API", "控件"].map((t, i) =>
                        box(() => Object.assign({width: "114px", height: "45px", borderRadius: "14px",
                            backgroundColor: p.tab === i ? "#33465E" : card}, center),
                        [text(t, 21, white)], () => {
                            if (!active) { p.index = 0; p.tab = i; }
                        })), {backgroundColor: card, borderRadius: "16px", justifyContent: "space-around"});
                }
                function overview() {
                    function score(label, key, tint) {
                        return col(169, 92, [text(label, 18, muted),
                            text(() => p[key], 33, tint)], {backgroundColor: card, borderRadius: "18px"});
                    }
                    return col(350, 334, [
                        row(350, 96, [score("API 通过 / 总数", "apiScore", mint),
                            score("控件用例通过", "drawScore", violet)]),
                        col(350, 120, [
                            row(306, 32, [text("整卡重建  /  局部更新", 19, white), text("P50", 17, violet)]),
                            row(306, 43, [text(() => p.done ? p.improve : "待测试", 32, mint),
                                text("端到端耗时变化", 17, muted)]),
                            row(306, 30, [text(() => p.info, 17, muted)])
                        ], {backgroundColor: card, borderRadius: "18px"}),
                        button(() => p.done ? "再次测试" : "开始测试", 350, 65, () => run(p), mint, bg),
                        text(() => p.done ? p.counts : "仅访问本机   ·   约 25 秒", 16, muted)
                    ], {justifyContent: "space-evenly"});
                }
                function pager(count) {
                    function move(by) {
                        p.index = (p.index + by + count) % count;
                    }
                    return row(326, 52, [button("上一页", 105, 46, () => move(-1)),
                        text(() => (p.index + 1) + " / " + count, 18, muted),
                        button("下一页", 105, 46, () => move(1))]);
                }
                function table(data, offset, label) {
                    const list = data.slice(offset, offset + 5);
                    return col(350, 268, [
                        row(336, 32, [text(label, 17, muted), text("P50    /    P95", 16, muted)]),
                        ...list.map((item, i) => col(350, 46, [
                            row(332, 24, [text(item.name, 17), text(stateLabel[item.state], 16,
                                stateColor[item.state])]),
                            row(332, 22, [text(item.n ? "n = " + item.n : "—", 15, muted),
                                text(item.state === "ok" ? fmt(item.us) + "   /   " +
                                    (item.n > 1 ? fmt(item.p95) : "单次") : item.detail, 16, muted)])
                        ], {backgroundColor: i % 2 ? bg : card, borderRadius: "8px"}))
                    ], {justifyContent: "flex-start"});
                }
                function empty() {
                    return col(350, 268, [text("还没有测试结果", 24),
                        text("从总览启动一次测试", 19, muted)]);
                }
                function apiView() {
                    if (!api.length) return empty();
                    const count = Math.ceil(api.length / 5);
                    return col(350, 334, [...Array.from({length: count}, (_, i) =>
                        when(() => p.index === i, () => table(api, i * 5, "接口与调用次数"))), pager(count)]);
                }
                function progress(value) {
                    return el("progress", {type: "horizontal", percent: value, style: {
                        width: "288px", height: "18px", strokeWidth: "10px", color: mint, layerColor: line
                    }});
                }
                function slider(value, change) {
                    return el("slider", {min: "0", max: "100", step: "1", value,
                        events: {change}, style: {width: "290px", height: "52px",
                            color: line, selectedColor: violet, blockColor: white}});
                }
                function toggle(checked, change) {
                    return el("switch", {checked, events: {change}, style: {
                        width: "70px", height: "40px", trackColor: mint, thumbColor: white,
                        uncheckedTrackColor: line}});
                }
                function input(value, click) {
                    return el("input", {type: "button", value, events: {click}, style: {
                        width: "150px", height: "52px", fontSize: "20px", borderRadius: "16px",
                        color: bg, backgroundColor: violet}});
                }
                function code(value) {
                    return el("qrcode", {value, style: {
                        width: "126px", height: "126px", backgroundColor: white, color: bg}});
                }
                function playground() {
                    return col(350, 268, [
                        row(292, 54, [text("开关", 21), text(() => p.enabled ? "开启" : "关闭", 19, mint),
                            toggle(() => p.enabled, e => { p.enabled = !!e.checked; })]),
                        row(292, 36, [text("进度条   /   滑块", 19, muted),
                            text(() => p.value + "%", 22, mint)]),
                        progress(() => String(p.value)),
                        slider(() => String(p.value), e => {
                            // The native change event reports progress; value is the input attribute.
                            const value = e.progress;
                            if (Number.isFinite(+value)) {
                                p.value = Math.round(+value);
                                p.hint = "滑块位置   " + p.value + "%";
                            }
                        }),
                        row(292, 63, [input("点击计数", () => {
                            p.taps++;
                            notify("TAP " + Number(p.enabled) + " " + p.value + " " + p.taps);
                        }),
                            text(() => p.taps + " 次", 22, violet)]),
                        text(() => p.hint, 16, muted)
                    ], {borderRadius: "20px", backgroundColor: card});
                }
                function timings(offset) {
                    const list = controls.slice(offset, offset + 5);
                    return col(350, 268, [
                        row(332, 32, [text("阶段中位数", 17, mint), text("耗时可重叠  ·  μs", 16, muted)]),
                        ...list.map((item, i) => col(350, 46, [
                            row(326, 23, [text(item.name, 17),
                                text(item.state === "ok" ? item.px + " px" : item.detail, 16, muted)]),
                            row(326, 22, item.state !== "ok" ? [] : [
                                text("JS  " + item.js, 16, muted), text("绘制  " + item.draw, 16, violet),
                                text("LCD  " + item.lcd, 16, mint)])
                        ], {backgroundColor: i % 2 ? bg : card, borderRadius: "8px"}))
                    ], {justifyContent: "flex-start"});
                }
                function gallery() {
                    return col(350, 334, [
                        when(() => p.index === 0, playground),
                        when(() => p.index === 1, () => col(350, 268, [
                            text("二维码   /   qrcode", 22), col(150, 150, [code("SF57")],
                                {borderRadius: "12px", backgroundColor: white}),
                            text("内容   SF57", 18, muted)], {justifyContent: "space-evenly"})),
                        ...[0, 1].map(i => when(() => p.index === i + 2, () =>
                            controls.length ? table(controls, i * 5, "控件更新至 LCD") : empty())),
                        ...[0, 1].map(i => when(() => p.index === i + 4, () =>
                            controls.length ? timings(i * 5) : empty())),
                        pager(6)
                    ]);
                }
                function readout(fixed) {
                    return col(300, 156, [text("SF57    /    运行负载", 19, muted),
                        text(fixed || (() => p.high ? "78%" : "24%"), 44, mint,
                            {width: "158px", height: "60px", textAlign: "center"}),
                        text("QuickApp    ·    390 × 450", 18, muted)
                    ], {backgroundColor: line, borderRadius: "20px"});
                }
                function testing() {
                    const value = () => p.high ? "78" : "24";
                    const targets = [
                        () => text(value, 52, mint, {width: "140px", height: "72px", textAlign: "center"}),
                        () => box(() => ({width: "160px", height: "70px", borderRadius: "16px",
                            backgroundColor: p.high ? mint : violet}), []),
                        () => progress(value),
                        () => slider(value, () => {}),
                        () => toggle(() => p.high, () => {}),
                        () => input(value, () => {}),
                        () => code(() => p.high ? "SF57-78" : "SF57-24"),
                        () => col(310, 160, [when(() => p.high, () => readout("78%")),
                            when(() => !p.high, () => readout("24%"))]),
                        () => col(310, 160, [readout()])
                    ];
                    return col(350, 380, [
                        text("正在测试", 29, mint),
                        text(() => p.note, 22),
                        col(350, 194, [
                            when(() => p.which < 0, () => text("QuickApp   /   API", 25, violet)),
                            ...targets.map((draw, i) => when(() => p.which === i, draw))
                        ], {backgroundColor: card, borderRadius: "22px"}),
                        text("测量中请勿触摸屏幕", 17, muted)
                    ], {justifyContent: "space-evenly"});
                }
                return col(390, 450, [header(), when(() => p.tab !== 3, tabbar),
                    when(() => p.tab === 0, overview), when(() => p.tab === 1, apiView),
                    when(() => p.tab === 2, gallery), when(() => p.tab === 3, testing)
                ], {backgroundColor: bg, justifyContent: "flex-start"});
            }
        };
    };
}
