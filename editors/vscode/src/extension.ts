import * as vscode from "vscode";
import {
  LanguageClient,
  LanguageClientOptions,
  ServerOptions,
} from "vscode-languageclient/node";

interface ProofObligation {
  function: string;
  kind: string;
  status: "proved" | "unknown" | "refuted";
  goal: string;
  rule: string;
  zpf1Certified?: boolean;
  zpf1Hash?: string;
  activeAssumptions?: string[];
  trustDeps?: string[];
  hint?: string;
  suggestedClause?: string;
  file?: string;
  line: number;
}

interface ProofStateResult {
  kind: string;
  package: string;
  targetTriple: string;
  proved: number;
  refuted: number;
  unknown: number;
  trustEntries: number;
  obligations: ProofObligation[];
}

interface ApplyClauseArgs {
  uri: string;
  line: number; // 0-based editor line
  clause: string;
}

let client: LanguageClient | undefined;
const proofStateByUri = new Map<string, ProofStateResult>();

function getServerPath(): string {
  const cfg = vscode.workspace.getConfiguration("zeno");
  return cfg.get<string>("serverPath", "zeno");
}

function isLiveProofStateEnabled(): boolean {
  const cfg = vscode.workspace.getConfiguration("zeno");
  return cfg.get<boolean>("liveProofState", true);
}

function shellQuote(value: string): string {
  if (process.platform === "win32") {
    return `"${value.replace(/"/g, '\\"')}"`;
  }
  return `'${value.replace(/'/g, "'\\''")}'`;
}

function runInTerminal(name: string, cmd: string): void {
  const terminal =
    vscode.window.terminals.find((t) => t.name === name) ??
    vscode.window.createTerminal(name);
  terminal.show(true);
  terminal.sendText(cmd, true);
}

function truncateText(text: string, maxLen: number): string {
  if (text.length <= maxLen) {
    return text;
  }
  return `${text.slice(0, maxLen - 1)}…`;
}

function buildHoverMarkdown(
  uri: vscode.Uri,
  zeroBasedLine: number,
  obs: ProofObligation[]
): vscode.MarkdownString {
  const md = new vscode.MarkdownString(undefined, true);
  md.isTrusted = { enabledCommands: ["zeno.applySuggestedClause"] };
  md.supportHtml = false;

  for (let i = 0; i < obs.length; i++) {
    const ob = obs[i];
    if (i > 0) {
      md.appendMarkdown("\n\n---\n\n");
    }
    const badge =
      ob.status === "proved"
        ? "$(check) **Proved**"
        : ob.status === "refuted"
          ? "$(error) **Refuted**"
          : "$(warning) **Unknown**";
    const certTag = ob.zpf1Certified ? " · `ZPF1 certified`" : "";
    md.appendMarkdown(`${badge} \`${ob.kind}\` — \`${ob.rule}\`${certTag}\n\n`);
    md.appendMarkdown(`Goal: \`${ob.goal}\`\n\n`);
    if (ob.zpf1Hash && ob.zpf1Hash.length > 0) {
      md.appendMarkdown(`Certificate: \`${ob.zpf1Hash.slice(0, 16)}…\`\n\n`);
    }
    if (ob.trustDeps && ob.trustDeps.length > 0) {
      md.appendMarkdown(
        `Trust dependencies: ${ob.trustDeps.map((t) => `\`${t}\``).join(", ")}\n\n`
      );
    }
    if (ob.activeAssumptions && ob.activeAssumptions.length > 0) {
      const shown = ob.activeAssumptions.slice(0, 6);
      md.appendMarkdown(
        `Active premises:\n${shown.map((a) => `- \`${a}\``).join("\n")}\n\n`
      );
    }
    if (ob.hint && ob.hint.length > 0) {
      md.appendMarkdown(`Hint: ${ob.hint}\n\n`);
    }
    if (ob.suggestedClause && ob.suggestedClause.length > 0) {
      const args: ApplyClauseArgs = {
        uri: uri.toString(),
        line: zeroBasedLine,
        clause: ob.suggestedClause,
      };
      const cmdUri = `command:zeno.applySuggestedClause?${encodeURIComponent(
        JSON.stringify(args)
      )}`;
      md.appendMarkdown(
        `[Apply suggested clause: \`${ob.suggestedClause}\`](${cmdUri})`
      );
    }
  }
  return md;
}

class ZenoProofCodeActionProvider implements vscode.CodeActionProvider {
  public static readonly providedCodeActionKinds = [
    vscode.CodeActionKind.QuickFix,
  ];

  provideCodeActions(
    document: vscode.TextDocument,
    range: vscode.Range | vscode.Selection
  ): vscode.CodeAction[] {
    const state = proofStateByUri.get(document.uri.toString());
    if (!state) {
      return [];
    }
    const targetLine1 = range.start.line + 1;
    const actions: vscode.CodeAction[] = [];
    const seen = new Set<string>();
    for (const ob of state.obligations) {
      if (ob.line !== targetLine1 || ob.status === "proved") {
        continue;
      }
      const clause = ob.suggestedClause?.trim();
      if (!clause || seen.has(clause)) {
        continue;
      }
      seen.add(clause);
      const action = new vscode.CodeAction(
        `Zeno: Insert suggested clause '${clause}'`,
        vscode.CodeActionKind.QuickFix
      );
      action.isPreferred = actions.length === 0;
      action.command = {
        command: "zeno.applySuggestedClause",
        title: `Insert '${clause}'`,
        arguments: [
          {
            uri: document.uri.toString(),
            line: range.start.line,
            clause,
          } satisfies ApplyClauseArgs,
        ],
      };
      actions.push(action);
    }
    return actions;
  }
}

export function activate(context: vscode.ExtensionContext): void {
  const workspaceRoot =
    vscode.workspace.workspaceFolders?.[0]?.uri.fsPath ?? ".";
  const serverPath = getServerPath();

  const serverOptions: ServerOptions = {
    command: serverPath,
    args: ["lsp", workspaceRoot],
  };

  const clientOptions: LanguageClientOptions = {
    documentSelector: [{ scheme: "file", language: "zeno" }],
    synchronize: {
      fileEvents: vscode.workspace.createFileSystemWatcher("**/*.{zn,toml}"),
    },
  };

  client = new LanguageClient(
    "zeno",
    "Zeno Language Server",
    serverOptions,
    clientOptions
  );

  const statusBar = vscode.window.createStatusBarItem(
    vscode.StatusBarAlignment.Right,
    95
  );
  statusBar.command = "zeno.refreshProofState";
  context.subscriptions.push(statusBar);

  const provedDecoration = vscode.window.createTextEditorDecorationType({
    after: {
      margin: "0 0 0 1.5em",
      color: new vscode.ThemeColor("testing.iconPassed"),
    },
    isWholeLine: true,
  });
  const unknownDecoration = vscode.window.createTextEditorDecorationType({
    after: {
      margin: "0 0 0 1.5em",
      color: new vscode.ThemeColor("editorWarning.foreground"),
    },
    isWholeLine: true,
  });
  const refutedDecoration = vscode.window.createTextEditorDecorationType({
    after: {
      margin: "0 0 0 1.5em",
      color: new vscode.ThemeColor("editorError.foreground"),
    },
    isWholeLine: true,
  });
  context.subscriptions.push(
    provedDecoration,
    unknownDecoration,
    refutedDecoration
  );

  const clearDecorations = (editor: vscode.TextEditor): void => {
    editor.setDecorations(provedDecoration, []);
    editor.setDecorations(unknownDecoration, []);
    editor.setDecorations(refutedDecoration, []);
  };

  const applyProofStateToEditor = (
    editor: vscode.TextEditor,
    state: ProofStateResult
  ): void => {
    const doc = editor.document;
    const total = state.proved + state.unknown + state.refuted;
    if (state.refuted > 0) {
      statusBar.text = `$(error) Zeno: ${state.refuted} refuted, ${state.proved}/${total} proved`;
      statusBar.backgroundColor = new vscode.ThemeColor(
        "statusBarItem.errorBackground"
      );
    } else if (state.unknown > 0) {
      statusBar.text = `$(warning) Zeno: ${state.proved}/${total} proved, ${state.unknown} unknown`;
      statusBar.backgroundColor = new vscode.ThemeColor(
        "statusBarItem.warningBackground"
      );
    } else if (total > 0) {
      statusBar.text = `$(shield) Zeno: ${state.proved}/${total} proved`;
      statusBar.backgroundColor = undefined;
    } else {
      statusBar.text = `$(shield) Zeno: verified`;
      statusBar.backgroundColor = undefined;
    }
    statusBar.tooltip = `Package: ${state.package} (${state.targetTriple}) · Trust entries: ${state.trustEntries}\nClick to refresh live zeno/proofState`;
    statusBar.show();

    const byLine = new Map<number, ProofObligation[]>();
    for (const ob of state.obligations) {
      if (ob.line < 1 || ob.line > doc.lineCount) {
        continue;
      }
      const list = byLine.get(ob.line) ?? [];
      list.push(ob);
      byLine.set(ob.line, list);
    }

    const provedOpts: vscode.DecorationOptions[] = [];
    const unknownOpts: vscode.DecorationOptions[] = [];
    const refutedOpts: vscode.DecorationOptions[] = [];

    for (const [line1, obs] of byLine.entries()) {
      const line0 = line1 - 1;
      const lineLen = doc.lineAt(line0).text.length;
      const range = new vscode.Range(line0, lineLen, line0, lineLen);
      const hoverMessage = buildHoverMarkdown(doc.uri, line0, obs);

      const refuted = obs.filter((o) => o.status === "refuted");
      const unknown = obs.filter((o) => o.status === "unknown");
      if (refuted.length > 0) {
        refutedOpts.push({
          range,
          hoverMessage,
          renderOptions: {
            after: {
              contentText: `✗ refuted: ${truncateText(refuted[0].goal, 64)}`,
            },
          },
        });
      } else if (unknown.length > 0) {
        const summary = unknown[0].suggestedClause
          ? `suggestion: ${unknown[0].suggestedClause}`
          : unknown[0].goal;
        unknownOpts.push({
          range,
          hoverMessage,
          renderOptions: {
            after: {
              contentText: `⚠ unknown (${unknown.length}): ${truncateText(summary, 64)}`,
            },
          },
        });
      } else {
        const certCount = obs.filter((o) => o.zpf1Certified).length;
        const label =
          obs.length === 1
            ? certCount > 0
              ? "✓ proved (ZPF1)"
              : "✓ proved"
            : certCount === obs.length
              ? `✓ ${obs.length} proved (ZPF1)`
              : `✓ ${obs.length} proved`;
        provedOpts.push({
          range,
          hoverMessage,
          renderOptions: {
            after: { contentText: label },
          },
        });
      }
    }

    editor.setDecorations(provedDecoration, provedOpts);
    editor.setDecorations(unknownDecoration, unknownOpts);
    editor.setDecorations(refutedDecoration, refutedOpts);
  };

  let refreshTimer: ReturnType<typeof setTimeout> | undefined;
  const refreshProofState = async (
    editor: vscode.TextEditor | undefined
  ): Promise<void> => {
    if (
      !editor ||
      editor.document.languageId !== "zeno" ||
      editor.document.uri.scheme !== "file"
    ) {
      statusBar.hide();
      return;
    }
    if (!isLiveProofStateEnabled() || !client) {
      clearDecorations(editor);
      statusBar.hide();
      return;
    }
    const docUri = editor.document.uri.toString();
    try {
      const result = await client.sendRequest<ProofStateResult | null>(
        "zeno/proofState",
        {
          textDocument: { uri: docUri },
        }
      );
      if (
        !result ||
        result.kind !== "zeno-lsp-proof-state" ||
        vscode.window.activeTextEditor?.document.uri.toString() !== docUri
      ) {
        return;
      }
      proofStateByUri.set(docUri, result);
      applyProofStateToEditor(editor, result);
    } catch {
      // Server may still be initializing; keep editor responsive without noise.
    }
  };

  const scheduleRefresh = (
    editor: vscode.TextEditor | undefined,
    delayMs: number
  ): void => {
    if (refreshTimer !== undefined) {
      clearTimeout(refreshTimer);
    }
    refreshTimer = setTimeout(() => {
      refreshTimer = undefined;
      void refreshProofState(editor);
    }, delayMs);
  };

  context.subscriptions.push(
    vscode.languages.registerCodeActionsProvider(
      { scheme: "file", language: "zeno" },
      new ZenoProofCodeActionProvider(),
      {
        providedCodeActionKinds:
          ZenoProofCodeActionProvider.providedCodeActionKinds,
      }
    ),
    vscode.commands.registerCommand(
      "zeno.runExample",
      (filePath: string, exampleName: string) => {
        const bin = shellQuote(getServerPath());
        const target = shellQuote(filePath || workspaceRoot);
        const filter = shellQuote(exampleName);
        runInTerminal("Zeno", `${bin} test ${target} --filter ${filter}`);
      }
    ),
    vscode.commands.registerCommand(
      "zeno.verifyFunction",
      (filePath: string, symbolName: string) => {
        const bin = shellQuote(getServerPath());
        const target = shellQuote(filePath || workspaceRoot);
        const filter = shellQuote(symbolName);
        runInTerminal("Zeno", `${bin} verify ${target} --filter ${filter}`);
      }
    ),
    vscode.commands.registerCommand("zeno.refreshProofState", () => {
      void refreshProofState(vscode.window.activeTextEditor);
    }),
    vscode.commands.registerCommand(
      "zeno.applySuggestedClause",
      async (rawArgs: ApplyClauseArgs | string) => {
        const args: ApplyClauseArgs | undefined =
          typeof rawArgs === "string"
            ? (JSON.parse(rawArgs) as ApplyClauseArgs)
            : rawArgs;
        if (!args || !args.uri || !args.clause) {
          return;
        }
        const uri = vscode.Uri.parse(args.uri);
        const doc = await vscode.workspace.openTextDocument(uri);
        const targetLine = Math.max(
          0,
          Math.min(args.line, Math.max(0, doc.lineCount - 1))
        );
        const indentMatch = doc.lineAt(targetLine).text.match(/^(\s*)/);
        const indent = indentMatch ? indentMatch[1] : "";
        const edit = new vscode.WorkspaceEdit();
        edit.insert(
          uri,
          new vscode.Position(targetLine, 0),
          `${indent}${args.clause}\n`
        );
        const applied = await vscode.workspace.applyEdit(edit);
        if (applied) {
          scheduleRefresh(vscode.window.activeTextEditor, 150);
        }
      }
    ),
    vscode.window.onDidChangeActiveTextEditor((editor) => {
      scheduleRefresh(editor, 50);
    }),
    vscode.workspace.onDidSaveTextDocument((doc) => {
      if (
        doc.languageId === "zeno" &&
        vscode.window.activeTextEditor?.document.uri.toString() ===
          doc.uri.toString()
      ) {
        scheduleRefresh(vscode.window.activeTextEditor, 50);
      }
    }),
    vscode.workspace.onDidChangeTextDocument((event) => {
      if (
        event.document.languageId === "zeno" &&
        vscode.window.activeTextEditor?.document.uri.toString() ===
          event.document.uri.toString()
      ) {
        scheduleRefresh(vscode.window.activeTextEditor, 350);
      }
    }),
    vscode.workspace.onDidCloseTextDocument((doc) => {
      proofStateByUri.delete(doc.uri.toString());
    }),
    vscode.workspace.onDidChangeConfiguration((event) => {
      if (event.affectsConfiguration("zeno.liveProofState")) {
        void refreshProofState(vscode.window.activeTextEditor);
      }
    })
  );

  void client.start().then(() => {
    scheduleRefresh(vscode.window.activeTextEditor, 150);
  });
}

export function deactivate(): Thenable<void> | undefined {
  proofStateByUri.clear();
  return client?.stop(2000);
}
