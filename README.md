# NFSMW Damage Mod

A vehicle damage mod for Need for Speed: Most Wanted (2005), based on the damage system implemented in [nfsu2-web](https://github.com/th0mk/nfsu2-web).

The original damage system was developed by Chrystian Farias (FRS) for Need for Speed: Underground 2, and has been ported and adapted to Most Wanted in this project.

## Build

Use Visual Studio 2022 with the **Desktop development with C++** workload, the v143 toolset and a Windows 10 or 11 SDK. The third-party dependencies are included in the repository.

1. Open `MWCrashingForeignCars.sln`.
2. Build **Release | x86**, which maps to the project's **Release | Win32** configuration.
3. Find `CrashingForeignCars.asi` in `Release/`.

From a Visual Studio Developer Command Prompt, the equivalent command is:

```cmd
msbuild MWCrashingForeignCars.sln /m /p:Configuration=Release /p:Platform=x86
```

## Install

Use the PC version of Need for Speed: Most Wanted 2005 (v1.3) with an ASI loader. Copy `Release/CrashingForeignCars.asi` and `CrashingForeignCars.ini` to the game's `scripts/` folder. Keep the INI beside the ASI under the same base name. When upgrading, merge the new INI settings into your existing configuration to keep your preferred hotkeys and damage limits.

## Telemetry

Telemetry is off by default. Set `Enabled=1` under `[Telemetry]` in `CrashingForeignCars.ini` and restart the game to collect and display it. With telemetry enabled, `UseConsole=0` opens the damage inspector and `UseConsole=1` opens the console. The console is also used if the inspector cannot open. The INI replaces the previous `CFC_TELEMETRY_CONSOLE` setting.

With telemetry disabled, the plugin skips recording impact samples, measuring displacement and publishing snapshots. Vehicle damage, hotkeys and text logging are available in both modes.

## Credits & Acknowledgements

- **[Chrystian Farias (FRS)](https://github.com/chrystianfarias)** — Original vehicle damage implementation and reverse-engineering work.
- **[th0mk / nfsu2.xyz](https://github.com/th0mk/nfsu2-web)** — Integration of the damage system into nfsu2-web, whose implementation served as the technical reference for this port.

Special thanks to both developers for their contributions to the Need for Speed modding community.

## License notices

See [LICENSE](LICENSE) for the upstream licenses and copyright notices. A project-wide license is pending maintainer confirmation.

## Disclaimer

This is an unofficial fan-made modification and is not affiliated with or endorsed by Electronic Arts.
