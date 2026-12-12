# SF57 LCD 快应用来源

本地验证使用 2026-12-12 下载的以下版本。GitHub 源码保持原样，适配由 [prepare.py](prepare.py) 在临时副本完成。

| 应用 | 来源与版本 | 实板副本的处理 |
| --- | --- | --- |
| 查单词 | [FDQWERT / 小米手环词典 1.2.1](https://github.com/FDQWERT/xiaomi-band-dict/releases/tag/v1.2.1) · MIT | 下载原版调试 RPK，解包后将 6,530 条记录按首字母分成 26 份，通过 system.file 读取，保持二分查找和近邻推荐。缩短键盘可视区，保留滚动。 |
| 掷骰子 | [open-vela / dice 1.0.3](https://github.com/open-vela/packages_apps/tree/66be7f4b5ca3c68064640dea19c5dcf5ff137b23/wearable/dice) · Apache-2.0 | 编译原 UX。补 storage 完成回调，未校时的记录按轮次显示，剔除动画未使用的 7–16 号资源。 |
| 今日任务 | [open-vela / multi_screen_todolist 1.0.0](https://github.com/open-vela/packages_apps/tree/66be7f4b5ca3c68064640dea19c5dcf5ff137b23/wearable/multi_screen_todolist) · Apache-2.0 | 调整矩形屏页头、日期、详情字号和留白，保留上游内置样例数据。 |
| 数学助手 | [zhonglisycn / byxz-mathassistant 1.4.0](https://github.com/zhonglisycn/byxz-mathassistant/tree/a8023e4b8e747e303e3da0f4cabae3807483827d) · MIT | 保留计算、方程、绘图等路由。关闭本板缺少的振动功能，补首页和设置页的 syncPad 方法，换页修复版将首帧和默认预设的上下留白统一为 5 像素，换用字体支持的左右键，隐藏上游映射到 sin 的 sinh 键。 |
| 性能实验室 | [本地 SF57 测试包](../../../docs/SF57_QUICKAPP_BENCH.md) | 保留独立包、原生计时支持和上次报告。 |

原始[查单词 RPK](https://github.com/FDQWERT/xiaomi-band-dict/releases/download/v1.2.1/com.dsh.banddict.debug.1.2.1.rpk) 的 SHA-256 为 `2273eeffbdebdb6ca2d6106937cd536c3c8f647586bb6aac97f3ceccfd0d3fe4`。按[作者说明](https://github.com/FDQWERT/xiaomi-band-dict)，词库包括 3,613 条高考词表数据及 2,917 条来自 [kajweb/dict](https://github.com/kajweb/dict) 的六级补充数据。上板验证包供本机开发测试，未独立核实词库、字体及运行时二进制的再发行授权。

精简样式只针对这些固定版本及 390 × 450 矩形 LCD，其他屏幕配置请保留原样式。
