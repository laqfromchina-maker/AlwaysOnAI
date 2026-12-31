# AlwaysOn AI

[简体中文](README.md) · English · [Download v0.1.1](https://github.com/laqfromchina-maker/AlwaysOnAI/releases/tag/v0.1.1) · [Release notes](RELEASE.md) · [MIT License](LICENSE)

A small desktop agent for Windows XP, written in C with classic Win32 controls. The XP executable is about **1.54 MiB**. Copy one EXE to the target PC and launch it. No separate .NET, Visual C++ redistributable, WebView or Office installation is required.

Chat uses an OpenAI Chat Completions compatible provider over the network. Bring your own API key. **Local viewing and editing work offline without a model.**

![Chinese chat UI on English Windows XP SP3](docs/xp-chat.png)

## Choose a build

| Target | File | Status |
|---|---|---|
| Windows XP SP3 x86 | `AlwaysOnAI-XP.exe` | Primary Unicode build. Chinese UI tested on an English XP virtual machine |
| Windows 7 or 2000 | `AlwaysOnAI-XP.exe` | Untested on both. Windows 2000 support is experimental |
| Simplified Chinese Windows 98 | `AlwaysOnAI-98.exe` | Experimental ANSI build. Depends on the local code page. Untested on Windows 98 |

`AlwaysOnAI-native.zip` includes both builds, a [Chinese quick start](native/docs/start.txt) and third-party materials. Check downloaded files against `SHA256SUMS.txt` from the same release. Both builds rely on standard Windows DLLs and `msvcrt.dll`. Stripped-down installations may lack required components.

## First run

1. Check the system clock, date and time zone. Press **Alt+M** to enter a full endpoint, model ID and API key. The defaults are `https://api.deepseek.com/chat/completions` and `deepseek-flash`.
2. Select **List models** to request up to 128 distinct model IDs from the same provider. For example, `/v1/chat/completions` maps to `/v1/models`. You can type an ID if discovery is unavailable. Reported window limits apply only to the matching endpoint and model.
3. Click **OK**, type “Reply with Connected” and press **Alt+S**. Use **Alt+T** to stop. Disable local tools if the model supports chat only.
4. To try a file task, enable local tools, press **Alt+D** and select an empty local directory. Leave permissions at **Ask every time**. Try “Create hello.txt with the word hello and read it back.” Check the recipient, target and contents of each approval.

Switch between up to eight recent connections during a session. The last confirmed URL, model and preferences are normally stored in `%APPDATA%\AlwaysOnAI\model.cfg`. Enter the key again after restarting. Keep keys out of URLs, model names, chat messages and global rules.

Press **Alt+G** for Settings. Automatic language selection prefers Simplified Chinese. To switch to English, choose **English** under Language, save and restart. The bundled font subset covers GB2312 Chinese characters and common punctuation. Some other characters may be missing. Starting the app at Windows sign-in is optional, off by default and scoped to the current user. Turn it off before moving the EXE.

![Settings on Windows XP](docs/xp-settings.png)

## Context and model requests

- **Window size is measured in tokens.** Choose Auto, 8K, 16K, 32K, 64K, 128K, 256K, 512K, 1M or No history. One K is 1,024 tokens. Auto uses the reported limit when available. Without metadata, the app assumes 1M for recognized models on the official DeepSeek endpoint and 32K otherwise. Manual choices respect known provider limits and the client ceiling of 1M.
- **The indicator beside the input** shows usage from the last request when reported, or a local estimate. The client reserves room for a reply. Actual token counts and available capacity depend on the provider. No history excludes previous turns from the request and leaves saved chats intact.
- **Automatic compaction is on by default.** Near 85% estimated usage, the client may make one extra request to the current model to summarize older material while keeping recent exchanges verbatim. Summaries stay in memory and can miss details. If compaction fails, saved records remain intact and recent turns take priority. If the provider explicitly reports a context overflow, the client can try compaction and retry once. Extra requests may incur charges.
- Reasoning effort defaults to the provider's settings. Explicit values require provider and model support. Revert to the default if the service rejects the parameter.
- Analysis-only subagents are off by default. When enabled, the main model can delegate serial or parallel requests to the same model. Automatic scheduling considers CPU and free memory. Subagents have no local tools, cannot delegate further and do not automatically receive previous chats. Task descriptions may include local data. Each delegation uses another API request.
- Edit global rules in **Settings**. The `AGENT.md` file holds up to 8 KiB and is sent to the main model and subagents. Model-proposed changes require separate approval and take effect next turn.

## Documents, web pages and C programs

Press **Alt+P** to open a local file. Manual viewing and editing make no model requests. Save edits as a new file to keep the original.

| Task | Example prompt | Scope |
|---|---|---|
| Documents and slides | Read report.docx and create a three-slide summary.pptx | DOCX paragraphs and PPTX text. A line containing only `---` separates slides. Up to 32 new slides with a title and 15 body lines per slide |
| Spreadsheets | Create inventory.xlsx with column headings in the first row | First sheet only. Edit cells locally. New files use tab-separated input with up to 128 columns and 8,192 cells |
| Web pages | Build a responsive index.html and check its title, viewport and image descriptions | Write HTML, CSS and JS. Static checks catch common markup issues. Text previews do not run scripts or fetch resources. Check layout and interaction in the target browser |
| C development | Write a C program to total prices, compile for x86, test it and report the result | Bundled TinyCC 0.9.27 handles one .c file with built-in standard C and Win32 headers. Build only by default. Cross-compile for x64 on request. A 32-bit XP host cannot run x64 output |
| PC maintenance | Report CPU count, memory and free space on the working drive | Basic system status, file listing and editing, Notepad and Calculator. Running .js and .vbs scripts requires Windows Script Host |

![Editing a spreadsheet on Windows XP](docs/xp-sheet.png)

The native document reader and writer support a limited subset of Office formats. OfficeCLI is not bundled. Office input files are capped at 4 MiB, with separate limits on internal XML and extracted text. **Saving a copy rebuilds the document.** Images, formulas, complex formatting and other worksheets are lost in the copy. Legacy DOC, XLS and PPT files and encrypted documents are unsupported.

The compiler is unpacked temporarily for each build. Output is limited to 2 MiB and existing executables are preserved under their original names. The model can use diagnostics to correct the source. An explicit test request runs only the newly compiled non-interactive program and returns its exit code and output. Compilation, test runs and scripts each have a 15-second limit. Captured output is capped at 8 KiB per process.

## Chats and backups

- Use the sidebar for recent chats or **Alt+H** to manage titles, groups, pins, archives and deletion. **Alt+N** starts a new chat without removing saved history. Reopening a chat resets permissions to Ask every time. Subsequent requests send history to the current provider according to the context settings.
- Press **Alt+B** to choose the last turn to keep. A branch leaves the original intact. Rolling back asks for confirmation and archives the complete original. Neither action undoes file changes or program execution.
- Completed turns are saved under `AlwaysOnAI\Chats` in **My Documents** and encrypted with Windows DPAPI for the current account. Automatic saving is unavailable without account encryption. Failed and canceled turns are omitted.
- Changing the folder in Settings copies records and keeps the old directory. Import older plain-text chats manually. Import leaves the originals in place. Folder and backup actions take effect immediately. Local deletion does not remove other copies, backups or data already sent to a provider.
- **Back up before moving to a new PC or reinstalling Windows.** Choose Back up in Settings and set a password of at least 10 characters. Backups use PBKDF2 and AES-256-GCM in a separate subfolder. Keep the entire directory and password for Restore on the target PC. Account-encrypted files alone may be unreadable after migration.

## Permissions and limits

**Ask every time** prompts for each local action. **Workspace access** allows file operations inside the selected folder. Outside access, launching apps, compiling and running programs still need approval. **Full access** requires confirmation for each turn and resets afterwards.

**Model requests may send file contents and tool results to your provider.** Scripts and compiled programs run with your Windows account's permissions. They can modify files outside the workspace, access the network or start child processes. Include directives may read external files during compilation. Stopping cannot undo completed work or guarantee termination of child processes.

- Text files and input for new documents are limited to 24 KiB each. Supported encodings include UTF-8, UTF-16 with a BOM and GBK. New text files default to UTF-8 with a BOM. Use ordinary local paths shorter than MAX_PATH. After a power loss on Windows 98 you may need to recover an interrupted save from a .bak file.
- Each task allows up to eight rounds of tool interaction and 16 operations. Request bodies are limited to 8 MiB and response bodies to 512 KiB regardless of token capacity.
- The client connects directly over IPv4 with bundled Mbed TLS and root certificates. Servers need TLS 1.2 and HTTP/1.1. Plain HTTP is limited to 127.0.0.1. Proxies, redirects, compression and streaming are unsupported. DNS resolution can delay cancellation. For certificate errors, check the clock, hostname and chain. Updating embedded roots requires rebuilding.

## Testing and building

The QEMU test VM used one emulated Pentium III, 1,024 MiB of RAM, a 640×480 desktop and a clean English Windows XP Professional SP3 x86 installation without extra runtimes or guest tools. XP tests covered the Chinese UI, C compilation and spreadsheet editing. Earlier builds also exercised DeepSeek over HTTPS, resumed chat, file operations, approvals, scripts and Notepad. Model discovery and delegation were tested with mock endpoints. Physical legacy PCs were not tested. See the [compatibility notes](native/docs/imports.md).

Build on 64-bit Windows with Visual Studio x86 C/C++ tools and runtime sources, the Windows SDK, PowerShell 5.1 or later and tar.exe. The release attachment `AlwaysOnAI-C-source.zip` includes pinned dependencies for an offline build. A regular checkout uses curl.exe to fetch missing dependencies and verifies SHA-256 digests.

```powershell
.\build.ps1
.\build.ps1 -Test
.\build.ps1 -Rebuild -Test -Cert -Bench
.\release.ps1
```

Builds go to `build\native` and releases to `dist`. Build checks cover PE headers, imports and CPU instructions. `-Test` runs C and loopback tests and requires WSH. `-Cert` needs Node.js and OpenSSL. `-Bench` needs an isolated desktop. `-Live` prompts for your key and makes potentially billable DeepSeek requests.

## License and distribution

The original AlwaysOn AI code is available under the [MIT License](LICENSE). Include the copyright and permission notices in copies or substantial portions of the software.

Third-party libraries, TinyCC, fonts and root certificates retain their own licenses. See the [third-party notices](native/docs/NOTICE.txt). Both release archives include `LICENSE` and `RELEASE.md` at the root. The binary archive includes third-party notices and license texts under `LICENSES` and TinyCC source under `SOURCES`.

OpenCode served as a design reference only. No OpenCode source was copied.
