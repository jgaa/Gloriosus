# Gloriosus

AI agent to run local models, cloud models, workflows, scheduled etc.

The app is aimed as a free and privacy centered alternative to commercial AI agents. 

## The name

*Gloriosus* is Latin for glorious, illustrious, but also boastful and vainglorious. In Plautus' Roman comedy *Miles Gloriosus* (The Braggart Soldier), the protagonist confidently tells stories about his imaginary accomplishments. More than 2,000 years later, this seems a remarkably appropriate name for an AI agent.

## Status
The Qt desktop skeleton includes six panes for features currently in development.

## Build and run

Use CMake 3.24+, a C++20 compiler, Ninja, SQLite 3.37+ development files, and Qt 6.8+ with Qt Network, Qt Concurrent, Qt Multimedia, Qt Quick, Quick Controls (Fusion), Quick Layouts, the QtCore QML module, and the SVG image format plugin.

For a native Linux build, install the [Vulkan build dependencies](#vulkan-on-linux) before running CMake. The Vulkan backend is enabled by default with Embedded llama. Linux builds with Embedded llama also use Qt DBus. The Models page uses the desktop’s XDG File Chooser portal for local file and directory selection.

```sh
git submodule update --init externals/logfault externals/qcoro externals/luau externals/whisper.cpp externals/ggml
cmake -S . -B build -G Ninja
cmake --build build
./build/bin/gloriosus
```

Use `cmake --build build --target gloriosus_qmllint` to lint the QML module.
Run `bash tests/run-all-tests.sh` to build and run the complete CTest catalog.
The context tests use deterministic providers to exercise all five policies,
including Smart's scoped event tools and batched JSON path.

For Native Light and Dark on KDE, install the KF6 ColorScheme development package and the Breeze color schemes. CMake enables the KDE integration when KF6 ColorScheme is available. The Flatpak enables it through the KDE SDK.

### Vulkan on Linux

In addition to the general build dependencies above, install the Vulkan development files, the `glslc` shader compiler, and the SPIR-V headers. On Debian or Ubuntu, run:

```sh
sudo apt install libvulkan-dev glslc spirv-headers
```

From the repository root, initialize the submodules and configure with Vulkan enabled. The explicit CMake options also work with an existing build directory that cached older defaults.

```sh
git submodule update --init externals/logfault externals/qcoro externals/luau externals/whisper.cpp externals/ggml
cmake -S . -B build -G Ninja -DGLORIOSUS_LOCAL_LLAMA=ON -DGGML_VULKAN=ON
cmake --build build
./build/bin/gloriosus
```

If CMake reports `missing: glslc`, install `glslc`. If it cannot find `SPIRV-HeadersConfig.cmake`, install `spirv-headers`. Rerun CMake after installing the missing package.

Running with GPU acceleration also requires a working Vulkan driver for your GPU. For a CPU-only build, configure with `-DGGML_VULKAN=OFF`.

### Embedded llama

CMake downloads the pinned llama.cpp source on the first configure. The Flatpak manifest supplies the pinned llama.cpp and SPIR-V Headers archives before the sandboxed build.

In **Settings → Models → Add provider**, choose **Embedded llama** and select a local GGUF model. The provider uses compatible Vulkan devices automatically and runs on CPU when none are available. It supports private chats without a server URL or API key and releases the model after each invocation.

Set `-DGLORIOSUS_LOCAL_LLAMA=OFF` to omit the provider.

## Flatpak

Install Flatpak Builder and the KDE 6.10 SDK and Platform. Initialize the same submodules before building.

```sh
flatpak-builder --user --install /tmp/gloriosus-flatpak-build eu.lastviking.Gloriosus.yml
flatpak run eu.lastviking.Gloriosus
```

The **Flatpak** GitHub Actions workflow builds `gloriosus-<version>.flatpak` for relevant changes to `main` and pull requests targeting it. Install a downloaded bundle with `flatpak install --user ./gloriosus-<version>.flatpak`.

To publish a release, select **Actions → Release GA → Run workflow** on `main`. The workflow reads the current version from `CMakeLists.txt`, attaches the latest successful matching build from `main`, and tags the commit that produced the bundle.

## Voice dictation

In Settings → Voice, choose your microphone, Whisper model, and languages. Download the model there or from the microphone dialog on first use. A cancelled or interrupted model download can resume when the server supports HTTP ranges. The microphone button in a chat records up to five minutes at a time and inserts the transcription into your editable draft. Whisper runs locally.

## Profiles and logging

Both launch modes accept `-p NAME` and `--profile NAME` to use an isolated profile under `profiles/` in the standard app data directory. A name is 1–64 ASCII letters, digits, hyphens, or underscores and starts with a letter or digit. To choose a directory directly, pass an absolute path or a relative path such as `./dev`. Each isolated profile has `config/preferences.ini`, a database at `data/gloriosus.sqlite3`, and an isolated `cache/` directory on Linux. Invoke `--help` for the CLI options.

```sh
./build/bin/gloriosus -p dev --log-file run.log --log-level debug
flatpak run eu.lastviking.Gloriosus \
  --profile dev \
  --log-file run.log --log-level debug
```

Relative log paths resolve under the selected profile’s `data/logs/` directory, or under the app’s standard data location in the default profile. File logging truncates the selected file at startup by default. Clear **Truncate existing log file at startup** in **Settings → Logging** to append to it on the next launch. The same page sets the stdout, file, and in-app log levels. CLI overrides apply to the current process. Stdout defaults to Info, file logging defaults to None, and the in-app level defaults to Debug in debug builds and Info in other builds. The Log pane retains the latest 1,000 messages in memory for the current session.

### MCP servers

Open **Tools → Add MCP server**. Save the connection, enable the server, choose **Refresh tools**, and enable the tools you want to expose. Only tool-capable private chat models can see the enabled tools. Calls still go through the approval gateway.

- **Network** requires a stateless MCP 2026-07-28 Streamable HTTP endpoint. Authentication supports X-API-Key, Bearer API key, or Basic on HTTPS. Unauthenticated HTTP is available for literal loopback addresses.
- **Stdio** uses an absolute executable and arguments entered as a JSON string array. On Linux, it requires Bubblewrap for isolation and `prlimit` from util-linux to limit process creation. The sandbox exposes the selected executable and system runtime without network or home-directory access. Pass needed credentials through explicitly allowlisted environment variables. If the enclosing sandbox prevents Bubblewrap from establishing isolation, stdio is unavailable.

See the [web search setup guide](doc/WebSearch.md) for providers, proxy overrides and SearXNG configuration.
