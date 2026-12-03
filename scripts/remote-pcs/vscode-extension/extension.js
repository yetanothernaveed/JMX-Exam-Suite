"use strict";

const { spawn } = require("child_process");
const fs = require("fs");
const path = require("path");
const vscode = require("vscode");

const LAST_QID_KEY = "jmx.lastQuestionId";
const JMX_BINARY = "/usr/local/bin/jmx";
const SUPPORTED_EXTENSIONS = new Set([".py", ".java", ".cpp"]);

let extensionContext;
let jmxTerminal;
let jmxPty;

function activate(context) {
    extensionContext = context;

    context.subscriptions.push(
        vscode.window.onDidCloseTerminal((terminal) => {
            if (terminal === jmxTerminal) {
                jmxTerminal = undefined;
                jmxPty = undefined;
            }
        }),
        vscode.commands.registerCommand("jmx.startSession", startSession),
        vscode.commands.registerCommand("jmx.submitCurrentFile", submitCurrentFile),
        vscode.commands.registerCommand("jmx.getQuestions", getQuestions),
        vscode.commands.registerCommand("jmx.getRecentSubmissions", getRecentSubmissions),
        vscode.commands.registerCommand("jmx.getBestSubmission", getBestSubmission),
        vscode.commands.registerCommand("jmx.getStats", getStats),
        vscode.commands.registerCommand("jmx.endSession", endSession)
    );

    const statusItems = [
        createStatusItem("$(play) Start", "Start an exam session with a student ID", "jmx.startSession", 101),
        createStatusItem("$(cloud-upload) Submit", "Submit the current file to the JMX server", "jmx.submitCurrentFile", 100),
        createStatusItem("$(cloud-download) Questions", "Fetch question files from the server", "jmx.getQuestions", 99),
        createStatusItem("$(history) Recent", "Show recent submissions for a question", "jmx.getRecentSubmissions", 98),
        createStatusItem("$(star) Best", "Show the best submission for a question", "jmx.getBestSubmission", 97),
        createStatusItem("$(graph) Stats", "Show statistics for the current session", "jmx.getStats", 96),
        createStatusItem("$(debug-stop) End", "End the current exam session", "jmx.endSession", 95)
    ];

    context.subscriptions.push(...statusItems);
}

function deactivate() {
    if (jmxTerminal) {
        jmxTerminal.dispose();
        jmxTerminal = undefined;
        jmxPty = undefined;
    }
}

function createStatusItem(text, tooltip, command, priority) {
    const item = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, priority);
    item.text = text;
    item.tooltip = tooltip;
    item.command = command;
    item.show();
    return item;
}

async function startSession() {
    try {
        const studentId = await promptForStudentId();
        if (studentId === undefined) {
            return;
        }

        runJmx(["start", "-i", studentId]);
    } catch (error) {
        showError(error);
    }
}

async function submitCurrentFile() {
    try {
        const file = getActiveWorkspaceFile();

        if (!SUPPORTED_EXTENSIONS.has(path.extname(file.relative).toLowerCase())) {
            throw new Error("Only .py, .java, and .cpp files can be submitted.");
        }

        await saveDocument(file.document);

        if (!(await isWritable(file.document.uri.fsPath))) {
            const choice = await vscode.window.showWarningMessage(
                `${file.relative} is read-only. Submitting it will send the file exactly as delivered by the exam server.`,
                { modal: true },
                "Submit Anyway"
            );
            if (choice !== "Submit Anyway") {
                return;
            }
        }

        const qid = await promptForQid(file.relative, inferQid(file.relative));
        if (qid === undefined) {
            return;
        }

        runJmx(["submit", "-q", qid, "-f", file.relative], file.folder.uri.fsPath);
    } catch (error) {
        showError(error);
    }
}

async function getQuestions() {
    try {
        const choice = await vscode.window.showWarningMessage(
            "Fetching questions again will overwrite files delivered by the server, including edits to writable files. Continue?",
            { modal: true },
            "Fetch Questions"
        );
        if (choice !== "Fetch Questions") {
            return;
        }

        runJmx(["get", "questions"]);
    } catch (error) {
        showError(error);
    }
}

async function getRecentSubmissions() {
    try {
        const qid = await promptForQid();
        if (qid === undefined) {
            return;
        }
        runJmx(["get", "recent-submissions", "-q", qid]);
    } catch (error) {
        showError(error);
    }
}

async function getBestSubmission() {
    try {
        const qid = await promptForQid();
        if (qid === undefined) {
            return;
        }
        runJmx(["get", "best-submission", "-q", qid]);
    } catch (error) {
        showError(error);
    }
}

async function getStats() {
    try {
        runJmx(["get", "stats"]);
    } catch (error) {
        showError(error);
    }
}

async function endSession() {
    try {
        const choice = await vscode.window.showWarningMessage(
            "End the current exam session?",
            { modal: true },
            "End Session"
        );
        if (choice !== "End Session") {
            return;
        }
        runJmx(["end"]);
    } catch (error) {
        showError(error);
    }
}

function getActiveWorkspaceFile() {
    const editor = vscode.window.activeTextEditor;
    if (!editor) {
        throw new Error("Open the file you want to submit first.");
    }

    const document = editor.document;
    if (document.uri.scheme !== "file" || document.isUntitled) {
        throw new Error("Save the file inside the exam workspace before submitting it.");
    }

    const folder = vscode.workspace.getWorkspaceFolder(document.uri);
    if (!folder || folder.uri.scheme !== "file") {
        throw new Error("The active file is not inside the exam workspace.");
    }

    const relativePath = path.relative(folder.uri.fsPath, document.uri.fsPath);
    if (!relativePath ||
        path.isAbsolute(relativePath) ||
        relativePath === ".." ||
        relativePath.startsWith(`..${path.sep}`)) {
        throw new Error("The active file is outside the exam workspace.");
    }

    // The kiosk opens /home/examkiosk/exam_workspace as its only workspace
    // folder, so this is the workspace-relative path jmx submit -f expects.
    const relative = relativePath.split(path.sep).join("/");
    if (relative.includes("\\")) {
        throw new Error("The file path contains a backslash, which JMX cannot submit.");
    }

    return { document, folder, relative };
}

async function saveDocument(document) {
    if (!document.isDirty) {
        return;
    }

    const saved = await document.save();
    if (!saved) {
        throw new Error("Could not save the current file. Check that it is writable.");
    }
}

async function isWritable(filePath) {
    try {
        await fs.promises.access(filePath, fs.constants.W_OK);
        return true;
    } catch {
        return false;
    }
}

function inferQid(relativeFile) {
    const parts = relativeFile.split("/");
    if (parts.length < 2) {
        return "";
    }

    const candidate = parts[0];
    return isValidQid(candidate) ? candidate : "";
}

async function promptForStudentId() {
    const answer = await vscode.window.showInputBox({
        title: "JMX",
        prompt: "Student ID for this exam session",
        placeHolder: "e.g. 22101123",
        ignoreFocusOut: true,
        validateInput: studentIdValidationMessage
    });

    if (answer === undefined) {
        return undefined;
    }

    const studentId = answer.trim();
    return studentIdValidationMessage(studentId) ? undefined : studentId;
}

function studentIdValidationMessage(candidate) {
    const value = String(candidate || "").trim();
    if (!value) {
        return "Student ID is required.";
    }
    if (value.length > 64) {
        return "Student ID is too long.";
    }
    if (!/^[A-Za-z0-9._-]+$/.test(value)) {
        return "Use letters, numbers, dots, hyphens, or underscores only.";
    }
    return undefined;
}

async function promptForQid(relativeFile, initialValue) {
    const remembered = extensionContext.workspaceState.get(LAST_QID_KEY, "");
    const value = initialValue || remembered || "";

    const answer = await vscode.window.showInputBox({
        title: "JMX",
        prompt: relativeFile ? `Question ID for ${relativeFile}` : "Question ID",
        placeHolder: "e.g. Q110",
        value,
        valueSelection: value ? [0, value.length] : undefined,
        ignoreFocusOut: true,
        validateInput: (candidate) => {
            return isValidQid(candidate.trim())
                ? undefined
                : "Question ID is required and cannot contain slashes.";
        }
    });

    if (answer === undefined) {
        return undefined;
    }

    const qid = answer.trim();
    await extensionContext.workspaceState.update(LAST_QID_KEY, qid);
    return qid;
}

function isValidQid(value) {
    return Boolean(value) &&
        value !== "." &&
        value !== ".." &&
        !/[\x00-\x1f\x7f/\\]/.test(value);
}

function runJmx(args, cwd) {
    const pty = ensureJmxTerminal();
    jmxTerminal.show(true);
    pty.enqueue({
        args,
        cwd: cwd || getWorkspaceRoot()
    });
}

function ensureJmxTerminal() {
    if (jmxPty && jmxTerminal) {
        return jmxPty;
    }

    jmxPty = new JmxPseudoterminal();
    jmxTerminal = vscode.window.createTerminal({
        name: "JMX",
        pty: jmxPty,
        iconPath: new vscode.ThemeIcon("rocket")
    });

    return jmxPty;
}

function getWorkspaceRoot() {
    const folder = (vscode.workspace.workspaceFolders || [])
        .find((candidate) => candidate.uri.scheme === "file");
    return folder ? folder.uri.fsPath : undefined;
}

function showError(error) {
    const message = error instanceof Error ? error.message : String(error);
    vscode.window.showErrorMessage(`JMX: ${message}`);
}

function jmxBinary() {
    return fs.existsSync(JMX_BINARY) ? JMX_BINARY : "jmx";
}

function displayArgument(value) {
    return /[\s"'\\$`]/.test(value) ? JSON.stringify(value) : value;
}

class JmxPseudoterminal {
    constructor() {
        this.writeEmitter = new vscode.EventEmitter();
        this.closeEmitter = new vscode.EventEmitter();
        this.onDidWrite = this.writeEmitter.event;
        this.onDidClose = this.closeEmitter.event;
        this.queue = [];
        this.current = undefined;
        this.closed = false;
        this.opened = false;
        this.columns = 100;
    }

    open(dimensions) {
        this.opened = true;
        if (dimensions) {
            this.columns = dimensions.columns || this.columns;
        }
        this.pump();
    }

    close() {
        this.closed = true;

        if (this.current) {
            this.current.kill();
            this.current = undefined;
        }

        this.writeEmitter.dispose();
        this.closeEmitter.dispose();
    }

    setDimensions(dimensions) {
        if (dimensions) {
            this.columns = dimensions.columns || this.columns;
        }
    }

    handleInput() {
        // This terminal is output-only. Exam commands are started by the buttons.
    }

    enqueue(job) {
        if (this.closed) {
            return;
        }

        this.queue.push(job);
        this.pump();
    }

    pump() {
        if (!this.opened || this.closed || this.current) {
            return;
        }

        const job = this.queue.shift();
        if (!job) {
            return;
        }

        const commandLine = ["jmx", ...job.args].map(displayArgument).join(" ");
        this.writeLine(`\x1b[2m$ ${commandLine}\x1b[0m`);

        let child;
        try {
            child = spawn(jmxBinary(), job.args, {
                cwd: job.cwd,
                env: {
                    ...process.env,
                    FORCE_COLOR: "1",
                    TERM: "xterm-256color",
                    COLUMNS: String(this.columns)
                },
                shell: false
            });
        } catch (error) {
            this.writeLine(`\x1b[31m[jmx] ${error.message}\x1b[0m`);
            this.pump();
            return;
        }

        this.current = child;

        child.stdout.setEncoding("utf8");
        child.stderr.setEncoding("utf8");

        const write = (text) => this.write(text);
        child.stdout.on("data", write);
        child.stderr.on("data", write);

        child.on("error", (error) => {
            this.writeLine(`\x1b[31m[jmx] ${error.message}\x1b[0m`);
        });

        child.on("close", (code, signal) => {
            this.current = undefined;

            if (signal) {
                this.writeLine(`\x1b[2m[jmx] terminated by ${signal}\x1b[0m`);
            } else if (code === 0) {
                this.writeLine("\x1b[2m[jmx] done\x1b[0m");
            } else {
                this.writeLine(`\x1b[31m[jmx] exited with status ${code}\x1b[0m`);
            }

            this.pump();
        });
    }

    write(text) {
        if (this.closed) {
            return;
        }

        // xterm.js needs CRLF; the CLI writes Unix newlines.
        this.writeEmitter.fire(text.replace(/\r?\n/g, "\r\n"));
    }

    writeLine(text) {
        this.write(`${text}\r\n`);
    }
}

module.exports = {
    activate,
    deactivate
};
