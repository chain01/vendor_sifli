// SPDX-License-Identifier: Apache-2.0
export default function(global, globalThis, window, $app_exports$, $app_evaluate$) {
    $app_exports$.default = {
        manifest: {
          "package": "com.example.sf57.bench",
          "name": "SF57 性能实验室",
          "versionName": "1.0.0",
          "versionCode": 1,
          "minPlatformVersion": 1000,
          "minAPILevel": 1,
          "deviceTypeList": [
            "watch"
          ],
          "features": [
            {
              "name": "system.app"
            },
            {
              "name": "system.router"
            },
            {
              "name": "system.configuration"
            },
            {
              "name": "system.device"
            },
            {
              "name": "system.brightness"
            },
            {
              "name": "system.audio"
            },
            {
              "name": "system.exchange"
            },
            {
              "name": "system.file"
            },
            {
              "name": "system.storage"
            },
            {
              "name": "system.fetch"
            },
            {
              "name": "system.battery"
            },
            {
              "name": "system.prompt"
            },
            {
              "name": "system.record"
            },
            {
              "name": "system.bench"
            }
          ],
          "permissions": [
            {
              "name": "hapjs.permission.INTERNET"
            }
          ],
          "config": {
            "logLevel": "log",
            "designWidth": 390
          },
          "display": {
            "backgroundColor": "#101621",
            "textColor": "#FFFFFF"
          },
          "router": {
            "entry": "pages/index",
            "pages": {
              "pages/index": {
                "component": "index"
              }
            }
          },
          "packageInfo": {
            "toolkit": "2.0.5",
            "component": true
          }
        },
        style: [],
        onShow() {}
    };
}
