// SPDX-License-Identifier: Apache-2.0
// This package is only selected for on-board API tests. It never clears
// other applications' data and never writes in the counter application.
export default function(global, globalThis, window, $app_exports$, $app_evaluate$) {
    const load = global.$app_require$ || $app_require$;
    function feature(name) {
        const mod = load("@app-module/system." + name);
        return mod.default || mod;
    }
    function invoke(mod, method, args) {
        return new Promise((resolve, reject) => {
            mod[method](Object.assign({}, args, {
                success: resolve,
                fail: (message, code) => reject(new Error(method + " " + code)),
                complete: function() {}
            }));
        });
    }
    function check(ok, detail) {
        if (!ok) throw new Error(detail);
    }
    let started = false;
    async function probe(vm) {
        const exchange = feature("exchange");
        async function report(status) {
            vm.status = status;
            await invoke(exchange, "set", {key: "sf57qa", scope: "global", value: status});
        }
        try {
            await report("device");
            const device = feature("device");
            const info = await invoke(device, "getInfo");
            check(info.screenWidth === 390 && info.screenHeight === 450 &&
                  info.screenShape === "rect", "display");
            const total = await invoke(device, "getTotalStorage");
            const free = await invoke(device, "getAvailableStorage");
            check(total.totalStorage === 4194304 && free.availableStorage > 0 &&
                  free.availableStorage <= total.totalStorage, "capacity");
            const locale = feature("configuration").getLocale();
            check(locale.language === "zh" && locale.countryOrRegion === "CN", "locale");
            vm.display = info.screenWidth + " × " + info.screenHeight + "   zh_CN";

            await report("brightness");
            const light = feature("brightness");
            const original = (await invoke(light, "getValue")).value;
            const level = original === 128 ? 192 : 128;
            check((await invoke(light, "getMode")).mode === 0, "mode");
            try {
                await invoke(light, "setValue", {value: level});
                check((await invoke(light, "getValue")).value === level, "set");
            } finally {
                await invoke(light, "setValue", {value: original});
            }
            check((await invoke(light, "getValue")).value === original, "restore");
            vm.light = original + " → " + level + " → " + original;

            await report("file");
            const file = feature("file");
            const uri = "internal://files/sf57-check.txt";
            const text = "SF57 文件读写";
            await invoke(file, "writeText", {uri, text});
            check((await invoke(file, "readText", {uri})).text === text, "file read");
            await invoke(file, "delete", {uri});
            const asset = await invoke(file, "readText", {uri: "/manifest.json"});
            check(JSON.parse(asset.text).package === "com.example.sf57.check", "asset");

            await report("storage");
            const storage = feature("storage");
            const key = "sf57.reboot";
            const value = "SiFli 57 持久化";
            const read = () => invoke(storage, "get", {key, default: "empty"});
            const old = await read();
            check(old === "empty" || old === value, "unexpected value");
            if (old === "empty") {
                await invoke(storage, "set", {key, value});
                check(await read() === value, "read back");
                check(storage.length === 1, "length");
                check(await invoke(storage, "key", {index: 0}) === key, "key");
                await report("SAVED");
            } else {
                await invoke(storage, "delete", {key});
                check(await read() === "empty" && storage.length === 0, "delete");
                await report("RESTORED");
            }
        } catch (e) {
            await report("FAIL " + vm.status + " " + String(e).slice(0, 42));
        }
    }

    $app_exports$.entry = function(exports) {
        exports.default = {
            data: {status: "Starting", display: "", light: ""},
            style: [],
            onShow() {
                if (started) return;
                started = true;
                probe(this);
            },
            template(vm) {
                const page = vm || this;
                function label(value, size, color) {
                    return aiot.__ce__("text", {
                        __vm__: page,
                        __opts__: {value, style: {fontSize: size, color, marginBottom: "12px"}}
                    }, []);
                }
                return aiot.__ce__("div", {
                    __vm__: page,
                    __opts__: {style: {
                        width: "100%", height: "100%", flexDirection: "column",
                        alignItems: "center", justifyContent: "center",
                        backgroundColor: "#0B344E"
                    }}
                }, [
                    label("SF32LB57  API", "28px", "#91E9E1"),
                    label(() => page.display, "25px", "#FFFFFF"),
                    label(() => page.light, "25px", "#FFFFFF"),
                    label(() => page.status, "26px", "#91E9E1")
                ]);
            }
        };
    };
}
