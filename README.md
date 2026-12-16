# Gloriosus

Gloriosus is a free, open-source desktop AI assistant built with privacy in mind.
Run models on your own computer or connect to an OpenAI-compatible server of your
choice. With a local model, you can chat without sending your conversation to a
cloud service.

![Gloriosus showing a private chat, with an assistant and model selected](images/gloriosus_screenshot.png)

## What you can do

- **Chat with local or hosted models.** Run GGUF models in private chats with the
  built-in llama.cpp provider or connect to an existing server.
- **Keep chats for later or start a private chat.** Choose how much conversation
  history the model sees with configurable context policies.
- **Dictate a message.** Whisper transcribes your speech locally and puts the
  result in your draft so you can edit it before sending.
- **Dictate a document.** The app allows you to pause, stop, restart and add existing audio-files and the transcribe the combine audio-file to a document.
- **Create an agentic workflow** and run it as many times you want against input (text, files, images - whatever your model supports).
- **Translate** from text or images (if your model has vision)
- **Give your assistant tools.** Enable web search and MCP tools for compatible
  models. Tool calls are subject to approval checks.

## Project status
Alpha release

## Get started

On Linux, look for a Flatpak bundle on the [Releases page](https://github.com/opensource-jgaacom/Gloriosus/releases).
The [build guide](doc/Build.md) covers native and Flatpak builds, including Vulkan
setup. Once the app is running, the [usage guide](doc/Usage.md) explains how to add
a model, set up dictation, and configure tools.

Gloriosus is in active development. See the [architecture guide](doc/Architecture.md)
to learn how the Qt desktop app is put together and where the project is headed.

## The name

*Gloriosus* is Latin for glorious, illustrious, but also boastful and vainglorious. In Plautus' Roman comedy *Miles Gloriosus* (The Braggart Soldier), the protagonist confidently tells stories about his imaginary accomplishments. More than 2,000 years later, this seems a remarkably appropriate name for an AI agent.

### On the web
- [Writig a desktop AI Agent from scratch](https://lastviking.eu/gloriosus_series/)

## License

[GNU General Public License, version 3](LICENSE).
