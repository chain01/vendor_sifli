// SPDX-License-Identifier: Apache-2.0
export default function(global, globalThis, window, $app_exports$, $app_evaluate$) {
    $app_exports$.default = {
        manifest: {
            package: "com.example.sf57.media",
            name: "SF57 录音与网络",
            versionName: "1.0.0",
            versionCode: 1,
            minPlatformVersion: 1000,
            deviceTypeList: ["watch"],
            features: [
                {name: "system.record"},
                {name: "system.audio"},
                {name: "system.fetch"},
                {name: "system.exchange"}
            ],
            permissions: [
                {name: "hapjs.permission.RECORD"},
                {name: "hapjs.permission.INTERNET"}
            ],
            config: {logLevel: "log", designWidth: 390},
            display: {backgroundColor: "#0B1829", textColor: "#FFFFFF"},
            router: {
                entry: "pages/index",
                pages: {"pages/index": {component: "index"}}
            }
        },
        style: [],
        onShow() {}
    };
}
