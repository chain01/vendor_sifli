# SF32LB57 EPD source notices

The following board resources are distributed under the [Apache License, Version 2.0](../LICENSES/Apache-2.0.txt). Other files retain their own license notices.

## SiFli E0470A03 waveform data

Copyright 2026 SiFli Technologies(Nanjing) Co., Ltd

The INIT and DU tables in [sf57_epd_waveform.h](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/src/sf57_epd_waveform.h) are the generated [SiFli-EPD-Platform waveform header](https://github.com/OpenSiFli/SiFli-EPD-Platform/blob/bb73797d436a4ce8a5ce6e726fb7ded28d7af370/project/dfu/dfu_waveform_data.h), included without changes. No waveform partition dump is needed.

## Apache NuttX

Copyright 2020 The Apache Software Foundation

This product includes software developed at
The Apache Software Foundation (http://www.apache.org/).

The demonstration in [epd_demo.h](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/epd_demo.h) adapts a subset of the glyphs from NuttX `libs/libnx/nxfonts/nxfonts_sans40x49b.h` for a monochrome framebuffer.
