// SPDX-License-Identifier: Apache-2.0
export default function(global, globalThis, window, $app_exports$, $app_evaluate$) {
    const load = global.$app_require$ || $app_require$;
    const loopback = "http://127.0.0.1:18080/sf57";
    let started = false;
    let testingAudio = false;
    let testingNetwork = false;

    function feature(name) {
        const mod = load("@app-module/system." + name);
        return mod.default || mod;
    }

    // Keep callback failures distinct from JS exceptions. Never publish a
    // URL, response body, recording path or arbitrary native error message.
    function failure(message, code) {
        return {detail: Number.isInteger(code) ? String(code) : "API"};
    }
    function detail(error) {
        if (error && error.detail) return error.detail;
        return "JS " + (error && error.name || "Error");
    }
    function call(mod, method, args) {
        return new Promise((resolve, reject) => {
            mod[method](Object.assign({}, args, {
                success: resolve,
                fail: (msg, code) => reject(failure(msg, code)),
                complete: function() {}
            }));
        });
    }
    async function report(page, key, value) {
        try {
            await call(feature("exchange"), "set", {key, scope: "global", value});
        } catch (err) {
            page.notice = "状态上报失败 " + detail(err);
        }
    }

    function play(uri, volume) {
        const audio = feature("audio");
        return new Promise((resolve, reject) => {
            let playing = false;
            audio.volume = volume;
            audio.onplay = () => { playing = true; };
            audio.onended = () => playing ? resolve() : reject({detail: "NO PLAY"});
            audio.onstop = () => reject({detail: "STOP"});
            audio.onerror = (msg, code) => reject(failure(msg, code));
            audio.src = uri;
            audio.play();
        });
    }

    async function playTone(page) {
        if (testingAudio) return;
        testingAudio = true;
        page.tone = "正在播放";
        page.result = "测试音 · 音量 12%";
        report(page, "sf57audio", "PLAY");
        try {
            await play("/test.wav", 0.12);
            page.result = "测试音播放完成";
            report(page, "sf57audio", "PASS TONE");
        } catch (err) {
            page.result = "测试音失败 · " + detail(err);
            report(page, "sf57audio", "FAIL TONE " + detail(err));
        } finally {
            page.tone = "播放测试音";
            testingAudio = false;
        }
    }

    // Only this button's click handler can start the microphone.
    async function recordAndPlay(page) {
        if (testingAudio) return;
        testingAudio = true;
        let stage = "RECORD";
        let recorder, recording, error;
        page.button = "录音中，请说话";
        page.buttonColor = "#FFAA82";
        page.result = "录制 2 秒后自动回放";
        report(page, "sf57audio", stage);
        try {
            recorder = feature("record");
            recording = await call(recorder, "start", {
                duration: 2000, sampleRate: 16000, numberOfChannels: 1, format: "wav"
            });
            if (!recording || !recording.uri || !(recording.duration > 0))
                throw {detail: "WAV"};
            stage = "PLAY";
            page.button = "正在回放";
            page.buttonColor = "#A1C5FF";
            page.result = "录音时长 " + recording.duration + " ms";
            report(page, "sf57audio", stage);
            await play(recording.uri, 0.2);
        } catch (err) {
            error = detail(err);
        }
        // The board closes the WAV before dispatching the playback callback.
        if (recording) {
            try {
                if (!recorder.remove()) throw {detail: "WAV"};
            } catch (err) {
                stage = "CLEAN";
                error = detail(err);
            }
        }
        if (error) {
            const labels = {RECORD: "录音失败", PLAY: "回放失败", CLEAN: "删除失败"};
            page.result = labels[stage] + " · " + error;
            page.button = "重新录音";
            report(page, "sf57audio", "FAIL " + stage + " " + error);
        } else {
            page.result = "回放完成 · 录音已删除";
            page.button = "再次录音";
            report(page, "sf57audio", "PASS " + recording.duration + "ms");
        }
        page.buttonColor = "#6AE6CF";
        testingAudio = false;
    }

    async function target() {
        // A manual retry may use a plain test endpoint supplied via NSH.
        // No credentials, query parameters or fragments are accepted.
        let option;
        try {
            option = await call(feature("exchange"), "get", {key: "sf57url", scope: "global"});
        } catch (err) {
            return loopback;
        }
        const url = option && option.value && option.value.trim();
        if (!url) return loopback;
        if (!/^https?:\/\/[a-z0-9._-]+(:[0-9]+)?(\/[^\s?#\\]*)?$/i.test(url))
            throw {detail: "URL"};
        return url;
    }

    async function probe(page, manual) {
        if (testingNetwork) return;
        testingNetwork = true;
        page.net = "请求中";
        page.networkInfo = "HTTP GET";
        report(page, "sf57net", "GET");
        let stage = "GET";
        try {
            const url = manual ? await target() : loopback;
            const local = url === loopback;
            stage = local ? "LOCAL" : "EXTERNAL";
            const reply = await call(feature("fetch"), "fetch", {
                url, method: "GET", responseType: "text", timeout: 5000
            });
            if (!reply || !Number.isInteger(reply.code)) throw {detail: "RESPONSE"};
            const code = reply.code;
            if (local ? code !== 200 : code < 200 || code >= 300)
                throw {detail: "HTTP " + code};
            const text = reply.data || "";
            if (local && text.trim() !== "SF57_OK") throw {detail: "BODY"};
            const bytes = encodeURIComponent(text).replace(/%[0-9A-F]{2}/g, ".").length;
            page.net = "HTTP " + code;
            page.networkInfo = (local ? "本机" : "外部") + " · 收到 " + bytes + " 字节";
            report(page, "sf57net", "PASS " + stage + " " + code + " " + bytes + "B");
        } catch (err) {
            page.net = "请求失败";
            page.networkInfo = stage + " · " + detail(err);
            report(page, "sf57net", "FAIL " + stage + " " + detail(err));
        } finally {
            testingNetwork = false;
        }
    }

    $app_exports$.entry = function(exports) {
        exports.default = {
            data: {
                tone: "播放测试音", button: "录音并回放", buttonColor: "#6AE6CF",
                result: "本机回放后自动删除",
                net: "等待请求", networkInfo: "HTTP GET", notice: ""
            },
            style: [],
            onShow() {
                if (started) return;
                started = true;
                report(this, "sf57audio", "READY");
                probe(this, false);
            },
            template(vm) {
                const page = vm || this;
                function label(value, fontSize, color) {
                    return aiot.__ce__("text", {
                        __vm__: page, __opts__: {value, style: {fontSize, color}}
                    }, []);
                }
                function box(style, children, click) {
                    const options = {style};
                    if (click) options.events = {click};
                    return aiot.__ce__("div", {__vm__: page, __opts__: options}, children);
                }
                const center = {alignItems: "center", justifyContent: "center"};
                const column = Object.assign({flexDirection: "column"}, center);
                function row(height, children) {
                    return box(Object.assign({height, width: "100%"}, center), children);
                }
                const wave = [10, 20, 32, 16, 40, 24, 12];
                const bars = wave.map(h => box({
                    width: "5px", height: h + "px", borderRadius: "3px",
                    marginLeft: "3px", marginRight: "3px", backgroundColor: "#6AE6CF"
                }, []));
                // 390 x 450. Tap x=195 at y=90, 225 or 352 to test the
                // speaker, microphone or HTTP client respectively.
                return box(Object.assign({
                    width: "100%", height: "100%", backgroundColor: "#0B1829"
                }, column), [
                    row("40px", [label("SF32LB57   QuickApp", "20px", "#A1C5FF")]),
                    row("110px", [
                        box({
                            width: "322px", height: "82px", borderRadius: "22px",
                            backgroundColor: "#203B58", alignItems: "center",
                            justifyContent: "space-around"
                        }, [
                            box(center, bars),
                            label(() => page.tone, "26px", "#FFFFFF")
                        ], () => playTone(page))
                    ]),
                    box(() => Object.assign({
                        width: "322px", height: "106px", borderRadius: "26px",
                        backgroundColor: page.buttonColor
                    }, column), [
                        label(() => page.button, "30px", "#0B1829"),
                        label("16 kHz · 单声道 · 2 秒", "19px", "#163B47")
                    ], () => recordAndPlay(page)),
                    row("52px", [label(() => page.result, "22px", "#FFFFFF")]),
                    box({
                        width: "322px", height: "78px", borderRadius: "22px",
                        backgroundColor: "#203B58", alignItems: "center",
                        justifyContent: "space-around"
                    }, [
                        label("重测网络", "23px", "#FFFFFF"),
                        label(() => page.net, "22px", "#8DEADA")
                    ], () => probe(page, true)),
                    row("44px", [label(() => page.notice || page.networkInfo, "19px", "#B7CEE9")])
                ]);
            }
        };
    };
}
