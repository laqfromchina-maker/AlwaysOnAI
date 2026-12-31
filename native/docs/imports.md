# 原生客户端的 Windows 兼容性检查

XP 版和 98 版均为 x86 PE32 程序，无 CLR 头。操作系统与子系统版本分别设为 5.00 和 4.00。两版的静态导入清单各包含 **9 个系统 DLL、158 个入口**，其中 144 个按名称导入，14 个按序号导入。详见 [XP 版清单](imports-XP.txt) 和 [98 版清单](imports-98.txt)。

## XP SP3 x86

核对基准为英文 XP SP3 安装盘 GRTMPFPP_EN 的系统文件导出表。两版的部分函数分别使用 Unicode 和 ANSI 入口，数量一致。KERNEL32 的计数包含用于保留对话更新时间的 `SetFileTime`。

| 系统 DLL | 每版静态导入数 |
|---|---:|
| KERNEL32 | 72 |
| USER32 | 35 |
| msvcrt | 14 |
| WSOCK32 | 14 |
| ADVAPI32 | 9 |
| GDI32 | 6 |
| SHELL32 | 3 |
| ole32 | 3 |
| COMDLG32 | 2 |

按序号导入的入口全部来自 WSOCK32，其序号为 3、4、7、8、9、12、16、18、19、23、52、111、115、116。复核时用 `dumpbin /imports` 查看成品，按名称或序号逐项对照原版系统 DLL 的 `dumpbin /exports` 输出。

另已在 XP SP3 导出表中核对以下 5 个动态入口。

- GDI32 的 `AddFontMemResourceEx`、`RemoveFontMemResourceEx` 和 `GetGlyphIndicesW` 用于进程内字体与字形检查。
- CRYPT32 的 `CryptProtectData` 和 `CryptUnprotectData` 用于当前账户的对话加密。账户加密不可用时，程序不会改用明文保存。

## Windows 2000 和 98

两套系统仍需实机或虚拟机验证。98 版在 NT 系统上另行动态查询 `ReplaceFileA`，在 Windows 98 上通过同目录备份和改名覆盖文件。请在目标系统复核中文显示、账户加密、联网、脚本和编译功能。上述导入清单仅覆盖客户端本身，内置编译器和生成的程序有各自的依赖。
