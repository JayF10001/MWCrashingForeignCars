# Changelog

## Unreleased

- Renamed the Visual Studio solution and project to `MWCrashingForeignCars`.
- Organised vehicle damage code, telemetry, dependencies and resources into dedicated directories.
- Added opt-in telemetry settings to `CrashingForeignCars.ini`. Disabled telemetry skips collecting impact metrics, calculating displacement statistics and publishing snapshots. The existing damage controls still work.
- Moved console selection from `CFC_TELEMETRY_CONSOLE` to the INI file.
- Documented build and installation steps and added a consolidated upstream license notice.
