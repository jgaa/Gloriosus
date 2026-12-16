# Using Gloriosus

## Local models

In **Settings → Models**, select **Embedded llama** to add local GGUF models. This
provider runs inside the app for private chats and needs no server URL or API key. It uses compatible
Vulkan devices when available and can run on the CPU.

To connect to an existing llama.cpp server or another compatible endpoint, add a
**General OpenAI** provider and configure its URL.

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

## MCP servers

Open **Tools → Add MCP server**. Save the connection, enable the server, choose **Refresh tools**, and enable the tools you want to expose. Only tool-capable private chat models can see the enabled tools. Calls still go through the approval gateway.

- **Network** requires a stateless MCP 2026-07-28 Streamable HTTP endpoint. Authentication supports X-API-Key, Bearer API key, or Basic on HTTPS. Unauthenticated HTTP is available for literal loopback addresses.
- **Stdio** uses an absolute executable and arguments entered as a JSON string array. On Linux, it requires Bubblewrap for isolation and `prlimit` from util-linux to limit process creation. The sandbox exposes the selected executable and system runtime without network or home-directory access. Pass needed credentials through explicitly allowlisted environment variables. If the enclosing sandbox prevents Bubblewrap from establishing isolation, stdio is unavailable.

See the [web search setup guide](WebSearch.md) for providers, proxy overrides and SearXNG configuration.
