# SF32LB57x controller support

The LCPU runs the Bluetooth controller in on-chip ROM. Its channel-zero
mailbox carries H4 commands, events and ACL packets. The HCPU uses the
openvela Bluetooth host. Both queue headers, controller configuration and
patch RAM must remain outside the allocator and non-cacheable.

The RF register definitions, RF sequencer and calibration algorithm in
`../sf57_rfcal.c`, and the two patch arrays in `lcpu_patch.inc`, come from
the SF32LB57x CMSIS sources in SiFli-SDK at commit
`a947792688465343d4abf2528d3962caec9d5969`. The upstream files carry the
Apache-2.0 license. The port binds calibration to the board clock and the
chip's read-only eFuse trims. It uses fixed scratch arrays and bounds
hardware-ready waits. The NuttX build consumes the local source files.

The host uses the ROM's RC-clock NVDS format and the chip's factory or
legacy UID-derived device address. The HCI driver holds the LP domain awake
from transport open until close. Controller power management can be extended
independently of the HCI packet interface.

[Upstream chip sources](https://github.com/OpenSiFli/SiFli-SDK/tree/a947792688465343d4abf2528d3962caec9d5969/drivers/cmsis/sf32lb57x)
