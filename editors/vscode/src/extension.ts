import * as vscode from "vscode";
import {
  LanguageClient,
  LanguageClientOptions,
  ServerOptions,
} from "vscode-languageclient/node";

let client: LanguageClient | undefined;

function getServerPath(): string {
  const cfg = vscode.workspace.getConfiguration("zeno");
  return cfg.get<string>("serverPath", "zeno");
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

  context.subscriptions.push(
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
    )
  );

  client.start();
}

export function deactivate(): Thenable<void> | undefined {
  return client?.stop(2000);
}
