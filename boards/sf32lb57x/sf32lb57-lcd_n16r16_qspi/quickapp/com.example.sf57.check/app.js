// SPDX-License-Identifier: Apache-2.0
// Direct QuickApp component entry point. The ROMFS contains the unpacked app.
export default function(global, globalThis, window, $app_exports$, $app_evaluate$) {
    $app_exports$.default = {
        manifest: {
            package: "com.example.sf57.check",
            name: "SF57 API Check",
            versionName: "1.0.0",
            versionCode: 1,
            minPlatformVersion: 1000,
            deviceTypeList: ["watch"],
            features: [
                {name: "system.device"},
                {name: "system.configuration"},
                {name: "system.storage"},
                {name: "system.brightness"},
                {name: "system.file"},
                {name: "system.exchange"}
            ],
            config: {logLevel: "log", designWidth: 390},
            display: {backgroundColor: "#0B344E", textColor: "#FFFFFF"},
            router: {
                entry: "pages/index",
                pages: {"pages/index": {component: "index"}}
            }
        },
        style: [],
        onCreate() {
            console.log("SF57QA onCreate");
        },
        onShow() {
            console.log("SF57QA onShow");
        }
    };
}
