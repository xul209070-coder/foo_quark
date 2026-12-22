# foo_quark

[English](README.en.md) · [更新日志](CHANGELOG.md) · [已知限制](docs/KNOWN_LIMITATIONS.md)

**foo_quark v0.4.0-beta** 是 Windows 上的原生 foobar2000 夸克网盘组件。它把云端音乐原始字节直接交给 foobar2000 的解码器，通过独立 SQLite 资料库保存云端歌单。

- 支持浏览目录、多选和递归导入、原文件直连、随机读取和跳转。
- 使用 Windows DPAPI 保存 Cookie。云端歌单、曲序、评分、历史和 CUE 映射可持久化。
- 通过宿主读取标签及封面。音频缓存驻留内存。
- 可选的 foobox 适配在原界面加入双工作区、歌单拖放、封面配色及缓存字节条。

下图来自合成资料的独立测试环境。

![foobox 浅色浏览面板](assets/foobox-light.png)

[深色面板](assets/foobox-dark.png) · [封面配色](assets/foobox-album-palette.png)

## 安装独立组件

1. 使用 Windows x64 与 foobar2000 **2.25.8 x64**。使用当前宿主的音频解码组件。
2. 在 foobar2000 的「参数选项 → 组件」安装 Release 提供的 foo_quark-v0.4.0-beta.fb2k-component，应用后重启。
3. 在「视图 → 音乐来源 → 浏览夸克网盘」进入设置，输入自己的夸克 Cookie 并检测登录。也可在 Default UI 布局编辑模式添加「夸克网盘浏览」元素。
4. 浏览文件夹，选择文件或目录，右键加入当前或指定的歌单。删除歌单条目只会移除引用。

独立组件不需要 foobox 或 JSplitter。包中包含 x64 组件 DLL 及许可证，无播放器、编解码器、主题或第三方面板。

## 可选 foobox 集成

先自行安装符合条件的 foobox 和 JSplitter，并准备 PowerShell 7.4+ 及 Node.js 24。使用匹配的 Release DLL 或先按下文构建。关掉目标播放器后，在源码目录运行以下命令。

    .\scripts\install-foobox.ps1 -Profile "$env:APPDATA\foobar2000-v2"

便携版传入自己的 profile 路径。已经通过组件管理器安装 DLL 时，可通过 -Dll 指定该 DLL。安装器校验原脚本指纹并生成适配，当前支持仍以列出的脚本 SHA-256 为准。点击「夸克网盘 → 浏览」即可展开嵌入面板，拖放到具体歌单行。[回滚说明](docs/ROLLBACK.md)

## 架构与构建

    夸克 API / WinHTTP → quark:// VFS + 内存缓存 → foobar2000 解码、DSP、输出
                              ↕
                    SQLite / DPAPI / 可选 JSplitter 适配

准备 VS 2022 x64 C++ 工具、Windows SDK、CMake 3.24+、Ninja 和 7-Zip，在 x64 Native Tools 环境运行以下命令。

    .\scripts\build.ps1 -Test

安装包输出到 dist/。脚本按固定哈希下载 SDK、SQLite 和 nlohmann/json。SDK 优先由 7-Zip 解压，支持系统默认安装路径或 PATH 中的 7z.exe。Node.js 可运行 foobox 脚本测试。独立宿主测试还需要 FFmpeg。[英文构建步骤](README.en.md) · [测试报告](docs/TEST_REPORT.md)

## 兼容范围与声明

发布验证覆盖 2.25.8 x64 上的 MP3、AAC/M4A、FLAC、高采样 PCM 和有限 CUE 样本。远程 SACD ISO、其他宿主版本和全部 DSP／输出组合仍属待验范围。[已知限制](docs/KNOWN_LIMITATIONS.md)

本项目为独立社区组件，与 foobar2000、夸克及 foobox 无官方隶属关系。使用者须遵循服务条款和法律，仅访问自己有权使用的账号及文件。请勿向 Issue 提交 Cookie、带签名的下载链接或私人资料库。

[许可证](LICENSE) · [第三方声明](THIRD_PARTY_NOTICES.md)
