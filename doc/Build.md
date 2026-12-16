# Build Gloriosus

Run the build commands from the repository root.

## Native build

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

Set `-DGLORIOSUS_LOCAL_LLAMA=OFF` to omit the provider. See the [usage guide](Usage.md#local-models) to add a GGUF model.

## Flatpak

Install Flatpak Builder and the KDE 6.10 SDK and Platform. Initialize the same submodules before building.

```sh
flatpak-builder --user --install /tmp/gloriosus-flatpak-build eu.lastviking.Gloriosus.yml
flatpak run eu.lastviking.Gloriosus
```

The **Flatpak** GitHub Actions workflow builds `gloriosus-<version>.flatpak` for relevant changes to `main` and pull requests targeting it. Install a downloaded bundle with `flatpak install --user ./gloriosus-<version>.flatpak`.

To publish a release, select **Actions → Release GA → Run workflow** on `main`. The workflow reads the current version from `CMakeLists.txt`, attaches the latest successful matching build from `main`, and tags the commit that produced the bundle.
