# AlwaysOn AI v0.1.0

[简体中文说明](https://github.com/laqfromchina-maker/AlwaysOnAI/blob/v0.1.0/README.md) · [English guide](https://github.com/laqfromchina-maker/AlwaysOnAI/blob/v0.1.0/README.en.md) · [GitHub Release](https://github.com/laqfromchina-maker/AlwaysOnAI/releases/tag/v0.1.0)

## 简体中文

面向 Windows XP 的原生 C 桌面智能体。XP 版约 1.54 MiB，复制一个 EXE 即可启动。模型服务需要网络与自己的 API 密钥，本地预览和编辑可离线使用。

- **模型与对话**　兼容 Chat Completions，支持手动识别模型、推理强度、分析型子任务、对话分组、分支与回退。密钥不随设置保存。
- **上下文**　可自动选择或设置 8K 至 1M tokens，也可不带历史。输入框旁显示上次实际用量或本地估算。默认接近 85% 时尝试额外调用一次当前模型压缩旧内容，可能计费。摘要只存在内存中，失败时优先保留近期上下文。服务明确提示超限时，可压缩后重试一次。
- **本地工具**　按 Alt+P 查看和编辑小型 DOCX、XLSX 首表、PPTX 文字及 HTML 源码。另存副本不保留复杂排版、公式和其他工作表。网页预览仅显示正文。TinyCC 可编译单文件 C 程序，支持 x86 和 x64 输出。
- **数据与权限**　成功问答默认使用当前 Windows 账户加密。换机或重装前，在“设置”中创建密码备份。旧版明文记录须手动迁移，原文件保留。请从最低权限开始，脚本及程序可以访问工作目录外的文件。

**下载**　XP 请选 `AlwaysOnAI-XP.exe`。简体中文 Windows 98 可试用 `AlwaysOnAI-98.exe`。双版本及第三方材料见 `AlwaysOnAI-native.zip`，离线构建用 `AlwaysOnAI-C-source.zip`，校验值见 `SHA256SUMS.txt`。

**验证范围**　单核、1 GiB 英文 XP SP3 x86 虚拟机验证了中文界面、C 编译和表格编辑。模型列表及子任务通过模拟接口验证。Windows 7、2000 和 98 未实测。请求体最大 8 MiB，响应体最大 512 KiB。实际窗口受服务商限制。

## English

A native C desktop agent for Windows XP. Copy one EXE to launch the app. The XP build is about 1.54 MiB. Chat requires network access and your own API key. Local viewing and editing work offline.

- **Models and chats** — Chat Completions support, manual model discovery, reasoning controls, analysis-only subagents, chat groups, branching and rollback. Saved preferences exclude API keys.
- **Context** — Choose Auto, 8K to 1M tokens or No history. The input area shows last reported usage or a local estimate. Near 85%, automatic compaction may make one extra billable request to the current model. Summaries stay in memory. Recent exchanges take priority on failure. An explicit overflow can trigger compaction and one retry.
- **Local tools** — Press Alt+P to view and edit small DOCX files, the first XLSX sheet, PPTX text and HTML source. Saved copies lose complex layouts, formulas and additional sheets. HTML previews show text only. TinyCC builds single-file C programs for x86 or x64.
- **Data and permissions** — Saved turns use Windows account encryption. Create a password-protected backup in Settings before moving or reinstalling. Import older plain-text chats manually. Original files remain in place. Start with Ask every time. Scripts and programs can access files outside the workspace.

**Downloads** — Use `AlwaysOnAI-XP.exe` for XP. `AlwaysOnAI-98.exe` is experimental for Simplified Chinese Windows 98. `AlwaysOnAI-native.zip` includes both builds and third-party materials. Use `AlwaysOnAI-C-source.zip` for offline builds and `SHA256SUMS.txt` for checksums.

**Testing and limits** — The Chinese UI, C compilation and spreadsheet editing were tested on an English XP SP3 x86 VM with one CPU and 1 GiB RAM. Discovery and delegation used mock endpoints. Windows 7, 2000 and 98 remain untested. Request and response limits are 8 MiB and 512 KiB respectively. Actual context capacity depends on the provider.

[第三方声明 · Third-party notices](native/docs/NOTICE.txt)
