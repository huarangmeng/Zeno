# Zeno for Visual Studio Code

Thin VS Code extension providing Zeno syntax highlighting (`.zn`) and Language Server Protocol integration by launching `zeno lsp`.

## Features

- TextMate syntax grammar covering Zeno declarations, bare verification clauses (`requires`, `ensures`, `writes`, `decreases`, `invariant`, `spec`, `lemma`), byte literals (`b'...'`), `example`, `benchmark`, `hole`, and `@Annotations`.
- Diagnostics, hover, go-to-definition, references, document symbols, code actions (quick-fixes), completion (dot-member and top-level with auto-import), inlay hints (effects and contracts), and code lenses (`Run example`, `Verify contracts`) powered directly by `zeno lsp`.

## Development

```bash
cd editors/vscode
npm install
npm run compile
```

Set `zeno.serverPath` in VS Code settings if `zeno` is not on your `PATH`.
