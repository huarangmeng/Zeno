# Zeno for Visual Studio Code

Thin VS Code extension providing Zeno syntax highlighting (`.zn`) and Language Server Protocol integration by launching `zeno lsp`.

## Features

- TextMate syntax grammar covering Zeno declarations, bare verification clauses (`requires`, `ensures`, `writes`, `decreases`, `invariant`, `spec`, `lemma`), byte literals (`b'...'`), `example`, `benchmark`, `hole`, and `@Annotations`.
- Diagnostics, hover, go-to-definition, references, document symbols, code actions (quick-fixes), completion (dot-member and top-level with auto-import), inlay hints (effects and contracts), and code lenses (`Run example`, `Verify contracts`) powered directly by `zeno lsp`.
- Live interactive formal verification powered by the `zeno/proofState` LSP request:
  - Status bar badge showing live proved / unknown / refuted / trust counts for the active file (click to refresh).
  - Per-line inline proof decorations (`✓ proved`, `✓ proved (ZPF1)`, `⚠ unknown`, `✗ refuted`) with rich Markdown hover showing active premises, solver rule, ZPF1 certificate hash, and trust dependencies.
  - One-click Quick Fix (`Zeno: Insert suggested clause`) and hover link applying `suggestedClause` directly into the buffer.

## Settings

- `zeno.serverPath`: Path to the `zeno` CLI executable used to launch `zeno lsp` (default: `zeno`).
- `zeno.liveProofState`: Enable or disable live `zeno/proofState` inline badges, status bar counts, and quick-fixes (default: `true`).

## Development

```bash
cd editors/vscode
npm install
npm run compile
```
