# foo_quark

**v0.4.6-beta** · Windows x64 · [下载与发布说明](https://github.com/xul209070-coder/foo_quark/releases/tag/v0.4.6-beta)

[English](README.en.md) · [更新日志](CHANGELOG.md) · [已知限制](docs/KNOWN_LIMITATIONS.md)

[音乐缓存档位、诊断日志与复测方法](docs/MUSIC_NETWORK.md)

[v0.4.4-beta CUE 标签恢复、专辑排序与验证](docs/CUE_METADATA.md)

[v0.4.5-beta 外置专辑封面与补扫](docs/EXTERNAL_ARTWORK.md)

[v0.4.6-beta 代码审计与回归结果](CODE_AUDIT.md)

对含问号的中文标签，可在夸克歌单右键选择「修复中文标签」，或从组件标签菜单选择「夸克：修复问号中文标签」。恢复值来自网盘音乐文件名和已索引的专辑目录，原始 WAV 保持原样。

**foo_quark** 是 Windows 上的原生 foobar2000 夸克网盘组件。它把云端音乐原始字节直接交给 foobar2000 的解码器，通过独立 SQLite 资料库保存云端歌单。

- 支持浏览目录、多选和递归导入、原文件直连、随机读取和跳转。
- 使用 Windows DPAPI 保存 Cookie。云端歌单、曲序、评分、历史和 CUE 映射可持久化。
- 通过宿主读取标签及封面。音频缓存驻留内存。
- 可选的 foobox 适配在原界面加入双工作区、歌单拖放、封面配色及缓存字节条。
- 支持外置 CUE、批量导入补缺、封面补扫和已有资料库的中文标签修复。标签修复依据可核验的文件名及目录，保留原始曲目和有效标签。
- 可选的音乐并发档位共享前台与预读 Range，支持整曲缓存、顺序下一曲预读及慢分片恢复。[网络档位说明](docs/MUSIC_NETWORK.md)

下图来自合成资料的独立测试环境。

![foobox 浅色浏览面板](assets/foobox-light.png)

[深色面板](assets/foobox-dark.png) · [封面配色](assets/foobox-album-palette.png)

## 安装独立组件

1. 使用 Windows x64 与 foobar2000 **2.25.8 x64**。使用当前宿主的音频解码组件。
2. 下载 `foo_quark-v0.4.6-beta.fb2k-component`，在 foobar2000 的「参数选项 → 组件」安装，应用后重启。已有 foobox 集成的用户请按下方流程更新 DLL 和脚本。
3. 在「视图 → 音乐来源 → 浏览夸克网盘」进入设置，输入自己的夸克 Cookie 并检测登录。也可在 Default UI 布局编辑模式添加「夸克网盘浏览」元素。
4. 浏览文件夹，选择文件或目录，右键加入当前或指定的歌单。删除歌单条目只会移除引用。

独立组件不需要 foobox 或 JSplitter。包中包含 x64 组件 DLL 及许可证，无播放器、编解码器、主题或第三方面板。

## 可选 foobox 集成

准备兼容的 foobox、JSplitter、PowerShell 7.4+ 和 Node.js 24。下载同版本的 `foo_quark-v0.4.6-beta-foobox.zip` 与组件包。解压 foobox ZIP，并用 7-Zip 从组件包提取 `x64/foo_quark.dll`。退出目标播放器，在解压后的适配包根目录执行以下命令，将 DLL 路径替换为实际解压位置。

    .\scripts\install-foobox.ps1 -Profile "$env:APPDATA\foobar2000-v2" -Dll "<解压目录>\x64\foo_quark.dll"

便携版将 `-Profile` 指向其实际 profile 目录，并先单独备份。主用 profile 的安装器会创建并校验关闭状态的完整备份。安装器依据脚本 SHA-256 原地生成适配，目标脚本版本未知时会停止。首次集成与升级均可用此命令。已有集成应在同一步更新 DLL 和脚本，以便安装器核对上次的安装记录。启动后点击「夸克网盘 → 浏览」，可将文件拖到具体歌单行。[回滚说明](docs/ROLLBACK.md)

v0.4.4-beta 从现有资料库恢复原生标签。需要整理曲序时，在夸克歌单的右键菜单选择「按专辑、碟号和曲号整理」。原有手工曲序会保留到执行该命令为止。

## 架构与构建

    夸克 API / WinHTTP → quark:// VFS + 内存缓存 → foobar2000 解码、DSP、输出
                              ↕
                    SQLite / DPAPI / 可选 JSplitter 适配

准备 VS 2022 x64 C++ 工具、Windows SDK、CMake 3.24+、Ninja 和 7-Zip，在 x64 Native Tools 环境运行以下命令。

    .\scripts\build.ps1 -Test

安装包输出到 dist/。脚本按固定哈希下载 SDK、SQLite 和 nlohmann/json。SDK 优先由 7-Zip 解压，支持系统默认安装路径或 PATH 中的 7z.exe。Node.js 可运行 foobox 脚本测试。独立宿主测试还需要 FFmpeg。[英文构建步骤](README.en.md) · [测试报告](docs/TEST_REPORT.md)

## 兼容范围与声明

测试覆盖 2.25.8 x64 上的 MP3、AAC/M4A、FLAC、高采样率 PCM、外置 CUE 样本，以及 foobox 的大型歌单标签恢复和 150% 物理 DPI 分栏压力测试。100%、125% 和 200% 覆盖脚本逻辑缩放。远程歌词匹配、SACD ISO、晚高峰 CDN、物理 DSD 输出、不同 DPI 显示器间移动和同时冷导入大库的布局及内存峰值仍待复测。[已知限制](docs/KNOWN_LIMITATIONS.md) · [测试报告](docs/TEST_REPORT.md)

本项目为独立社区组件，与 foobar2000、夸克及 foobox 无官方隶属关系。使用者须遵循服务条款和法律，仅访问自己有权使用的账号及文件。请勿向 Issue 提交 Cookie、带签名的下载链接或私人资料库。

[许可证](LICENSE) · [第三方声明](THIRD_PARTY_NOTICES.md)
