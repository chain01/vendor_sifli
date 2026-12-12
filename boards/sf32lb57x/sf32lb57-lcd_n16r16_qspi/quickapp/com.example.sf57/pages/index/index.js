// SPDX-License-Identifier: Apache-2.0
export default function(global, globalThis, window, $app_exports$, $app_evaluate$) {
    $app_exports$.entry = function(exports) {
        exports.default = {
            data: {count: 0},
            style: [],
            tap() {
                this.count++;
                console.log("SF57QA click=" + this.count);
            },
            template(vm) {
                const page = vm || this;
                function label(value, size, color) {
                    return aiot.__ce__("text", {
                        __vm__: page,
                        __opts__: {
                            value: value,
                            style: {fontSize: size, color: color}
                        }
                    }, []);
                }
                return aiot.__ce__("div", {
                    __vm__: page,
                    __opts__: {
                        style: function() {
                            return {
                                width: "100%", height: "100%",
                                flexDirection: "column",
                                alignItems: "center", justifyContent: "center",
                                backgroundColor: page.count % 2 ? "#593684" : "#0B344E"
                            };
                        },
                        events: {click: function() { page.tap(); }}
                    }
                }, [
                    label("SF32LB57  QuickApp", "28px", "#91E9E1"),
                    label(function() { return String(page.count); }, "96px", "#FFFFFF"),
                    label("轻触屏幕计数", "24px", "#FFFFFF")
                ]);
            }
        };
    };
}
