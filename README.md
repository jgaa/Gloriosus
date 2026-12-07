# Gloriosus

AI agent to run local models, cloud models, workflows, scheduled etc.

The app is aimed as a free and privacy centered alternative to commercial AI agents. 

## The name

*Gloriosus* is Latin for glorious, illustrious, but also boastful and vainglorious. In Plautus' Roman comedy *Miles Gloriosus* (The Braggart Soldier), the protagonist confidently tells stories about his imaginary accomplishments. More than 2,000 years later, this seems a remarkably appropriate name for an AI agent.

## Status
The Qt desktop skeleton includes six panes for features currently in development.

## Build and run

Use CMake 3.24+, a C++20 compiler, Ninja, and Qt 6.8+ with Qt Network, Qt Quick, Quick Controls (Fusion), Quick Layouts, the QtCore QML module, and the SVG image format plugin.

```sh
git submodule update --init externals/logfault externals/qcoro
cmake -S . -B build -G Ninja
cmake --build build
./build/bin/gloriosus
```

Use `cmake --build build --target gloriosus_qmllint` to lint the QML module.

For Native Light and Dark on KDE, install the KF6 ColorScheme development package and the Breeze color schemes. CMake enables the KDE integration when KF6 ColorScheme is available. The Flatpak enables it through the KDE SDK.

## Flatpak

Install Flatpak Builder and the KDE 6.10 SDK and Platform. Initialize the same logfault and QCoro submodules before building.

```sh
flatpak-builder --user --install /tmp/gloriosus-flatpak-build eu.lastviking.Gloriosus.yml
flatpak run eu.lastviking.Gloriosus
```

## Profiles and logging

Both launch modes accept `--profile DIR` to use an isolated profile. Its preferences are stored in `config/preferences.ini`, with data under `data/` and cache under `cache/` on Linux. Invoke `--help` for the CLI options.

```sh
./build/bin/gloriosus --profile "$HOME/.local/share/gloriosus/dev" --log-file run.log --log-level debug
flatpak run eu.lastviking.Gloriosus \
  --profile "$HOME/.var/app/eu.lastviking.Gloriosus/data/profiles/dev" \
  --log-file run.log --log-level debug
```

Relative log paths resolve under the selected profile’s `data/logs/` directory, or under the app’s standard data location in the default profile. File logging appends to the selected file. Open Settings → Logging to configure stdout, file, and in-app log levels for the next launch. CLI overrides apply to the current process. Stdout defaults to Info, file logging defaults to None, and the in-app level defaults to Debug in debug builds and Info in other builds. The Log pane retains the latest 1,000 messages in memory for the current session.
