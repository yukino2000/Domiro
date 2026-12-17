<h1 align="center">Domiro</h1>
<p align="center"><strong>Desktop pets for AI agents, built on a desktop rendering framework.</strong></p>
<p align="center">
  <a href="#install">Install</a> ·
  <a href="https://github.com/yukino2000/Domiro/releases/latest">Download</a> ·
  <a href="docs/README.md">Docs</a> ·
  <a href="docs/quickstart.md">Quickstart</a> ·
  <a href="docs/reference/README.md">Public API</a> ·
  <a href="examples/">Examples</a> ·
  <a href="skills/domiro/SKILL.md">Agent skill</a> ·
  <a href="docs/zh-CN.md">中文</a>
</p>

[![Watch the houseboat at sunset behind Windows desktop icons](docs/assets/houseboat.jpg)](https://raw.githubusercontent.com/yukino2000/Domiro/main/examples/houseboat/houseboat.mp4)

**[Watch the desktop demo (1:15, MP4)](https://raw.githubusercontent.com/yukino2000/Domiro/main/examples/houseboat/houseboat.mp4)** · **[Explore the Whale Girl 2 project](examples/whale-girl/)**

The houseboat runs behind the desktop icons. Watch the camera orbit the deck and the light change from sunset to sunrise. To try the character on Windows, run `domiro scene preview --project ./examples/whale-girl` from the repository root. The character assets are separate from Domiro’s MIT license.

**Offline agent guide:** run `domiro skill show` for the full text or `domiro skill path` for its local path. Both npm and release archives include the [quickstart](docs/quickstart.md).

## What is Domiro?

Domiro lets AI agents build and control desktop pets. When a task finishes, your agent can ask a character to wave, bring a card into view, or wait for a reply. **The agent calls a named action. Domiro handles the animation, input, and rendering.** No screenshots, simulated clicks, or per-frame instructions.

In the [motion card](examples/property-motion/domiro.project.json) example, clicking **Arc** and calling `arc` from an agent start the same animation:

```sh
domiro actions call arc --run <run-id>
```

The card follows a 1.8-second curve across the desktop. Type a draft and play it again. The same input field moves with the card, so your text stays put.

### Why Domiro?

- **Give agents tools, not screen coordinates.** Define actions and their inputs in JSON. An agent can discover them through the CLI or Model Context Protocol (MCP). Choose which events the app publishes back. A local keystroke stays local unless your app shares it.
- **Build more than a pet.** Create desktop overlays, interactive wallpapers, and floating controls. Put a live web page on a 2D canvas or use it as a texture on a 3D surface. In 3D, a character can walk behind the page and step back in front using scene depth.
- **Keep the app running without the agent.** Describe scenes and animation tracks in files. Add JS/TS or C/C++ for custom behavior. Build a standalone app that keeps responding to the user after the agent disconnects.

### Inspired by Godot

Domiro draws on [Godot](https://godotengine.org/)'s approach to scenes, animation tracks, and shaders. A track can animate a shader parameter just as it can move a character. Domiro brings those ideas to the desktop: an agent can trigger the whole sequence with one action. You don't need to install Godot or open an editor.

## Install

On **Windows or Linux x64**, install [Domiro](https://www.npmjs.com/package/domiro) with **one** of these commands. The package manager selects the native tools for your platform.

```sh
npm install -g domiro
```

```sh
bun add -g domiro
```

Try it from any writable directory. This creates a project and renders its first frame to `my-desk.tga` without a GPU or an agent:

```sh
domiro --version
domiro init my-desk
domiro scene render --project my-desk --backend cpu --output my-desk.tga
```

**Prefer a portable download?** Extract the [release archive](https://github.com/yukino2000/Domiro/releases/latest) for your platform and add its `bin` directory to `PATH`.

The CLI runs on Node.js 22.16+ or Bun. Both distributions include QuickJS and the web bridge. Only projects with web surfaces download Chromium (CEF) on first use. People running the standalone apps you build don't need the CLI, Node.js, or Bun.

## Try the motion card

The examples are in the source repository. From its root in Windows PowerShell:

```powershell
$run = domiro scene preview --project ./examples/property-motion | ConvertFrom-Json
domiro actions list --run $run.runId
domiro actions call arc --run $run.runId
```

Try `zigzag` instead of `arc`. To connect an MCP client, use `domiro mcp --run <run-id>` with the ID returned by the preview. When finished, run `domiro runs stop --run $run.runId`.

[How it works](docs/guides/architecture.md) · [First frame without scripts](docs/README.md#示例项目) · [Agent integration](skills/domiro/SKILL.md) · [MIT](LICENSE)
