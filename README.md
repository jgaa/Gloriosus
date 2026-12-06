# Gloriosus

AI agent to run local models, cloud models, workflows, scheduled etc.

The app is aimed as a free and privacy centered alternative to commercial AI agents. 

## The name

*Gloriosus* is Latin for glorious, illustrious, but also boastful and vainglorious. In Plautus' Roman comedy *Miles Gloriosus* (The Braggart Soldier), the protagonist confidently tells stories about his imaginary accomplishments. More than 2,000 years later, this seems a remarkably appropriate name for an AI agent.

## Status
The Qt desktop skeleton includes six panes for features currently in development.

## Build and run

Use CMake 3.24+, a C++20 compiler, Ninja, and Qt 6.8+ with Qt Quick, Quick Controls (Fusion), Quick Layouts, the QtCore QML module, and the SVG image format plugin.

```sh
git submodule update --init externals/logfault
cmake -S . -B build -G Ninja
cmake --build build
./build/bin/gloriosus
```

Use `cmake --build build --target gloriosus_qmllint` to lint the QML module.

## Flatpak

Install Flatpak Builder and the KDE 6.10 SDK and Platform. Initialize the same logfault submodule before building.

```sh
flatpak-builder --user --install /tmp/gloriosus-flatpak-build io.github.jgaa.Gloriosus.yml
flatpak run io.github.jgaa.Gloriosus
```

## Profiles and logging

Both launch modes accept `--profile DIR` to use an isolated profile. Its preferences are stored in `config/preferences.ini`, with data under `data/` and cache under `cache/` on Linux. Invoke `--help` for the CLI options.

```sh
./build/bin/gloriosus --profile "$HOME/.local/share/gloriosus/dev" --log-file run.log --log-level debug
flatpak run io.github.jgaa.Gloriosus \
  --profile "$HOME/.var/app/io.github.jgaa.Gloriosus/data/profiles/dev" \
  --log-file run.log --log-level debug
```

Relative log paths resolve under the selected profile’s `data/logs/` directory, or under the app’s standard data location in the default profile. File logging appends to the selected file. The Settings dialog saves logging preferences for the next launch, and CLI overrides apply to the current process.
