# Platinum Demo Recomp

A native Windows port of **Platinum Demo: Final Fantasy XV** (PlayStation 4, CUSA04568), the free 2016 demo that is no
longer available to download.

> **No game files are included.** You need your own copy of the demo. This project is not affiliated with or endorsed
> by Square Enix or Sony Interactive Entertainment.

**Status: early development.** Nothing to download yet.

## How it works

The PlayStation 4 has an x86-64 processor, so the demo's own code runs directly on your CPU. The console's system
libraries are reimplemented, and its GPU commands and shaders are translated to Vulkan. That runtime comes from
[shadPS4](https://github.com/shadps4-emu/shadPS4), with changes for this game.

## License

GPL-2.0-or-later, the license of shadPS4. See [LICENSE](LICENSE).
