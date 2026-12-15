<h1 align="center">Domiro</h1>
<p align="center"><strong>Desktop pets for AI agents, built on a desktop rendering framework.</strong></p>
<p align="center">
  <a href="https://github.com/yukino2000/Domiro/releases/latest">Download</a> ·
  <a href="docs/README.md">Docs</a> ·
  <a href="docs/quickstart.md">Quickstart</a> ·
  <a href="docs/reference/README.md">Public API</a> ·
  <a href="examples/">Examples</a> ·
  <a href="skills/domiro/SKILL.md">Agent skill</a> ·
  <a href="docs/zh-CN.md">中文</a>
</p>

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

### Try the motion card

Download the [portable toolkit](https://github.com/yukino2000/Domiro/releases/latest) for Windows or Linux x64. Extract the whole archive and put its `bin` directory on your `PATH`. The CLI uses Node.js 22.16+ or Bun. QuickJS and the web bridge are included; only projects with web surfaces fetch Chromium (CEF) on first use.

The examples are in the source repository. From its root in Windows PowerShell:

```powershell
$run = domiro scene preview --project ./examples/property-motion | ConvertFrom-Json
domiro actions list --run $run.runId
domiro actions call arc --run $run.runId
```

Try `zigzag` instead of `arc`. To connect an MCP client, use `domiro mcp --run <run-id>` with the ID returned by the preview. When finished, run `domiro runs stop --run $run.runId`.

[How it works](docs/guides/architecture.md) · [First frame without scripts](docs/README.md#示例项目) · [Agent integration](skills/domiro/SKILL.md) · [MIT](LICENSE)
