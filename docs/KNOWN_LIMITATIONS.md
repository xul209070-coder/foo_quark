# Beta 支持范围与已知限制

- 发布验证使用 Windows x64 和 foobar2000 2.25.8 x64。其他版本、32 位及 ARM 未验证。
- 原始字节读取、随机跳转及续签由组件提供。播放、标签及封面支持取决于宿主解码器。
- 已测试 CBR/VBR MP3、M4A/AAC、FLAC、352.8 kHz PCM WAV 和有限外置 CUE 样本。APE、ALAC、DSF、DFF、更多多声道布局、DSP 与物理输出设备未逐一验证。
- 一份实际云端文件扩展名为 MP3，内容为分片 MP4/AAC。foobar2000 2.25.8 读取正确扩展名的原件仍报错。将容器重封装为普通 M4A 后通过播放与跳转，AAC 包不变。组件自身不重封装。
- ISO 文件可浏览。远程 SACD 分轨、声道区域和 DSD 输出尚未用真实 ISO 验证。
- 缓存条显示真实驻留的文件字节区间。压缩音频的字节位置与播放时间不线性对应。多源 CUE 无单一字节轴。
- foobox 适配只适用于安装器列出的脚本指纹，未知 foobox/JSplitter 版本未经验证。Windows 菜单和滚动条沿用系统控件绘制。
- 认证、权限、限流、CDN 和接口稳定性由夸克控制。组件遵守平台访问权限及会员限制。

[测试记录](TEST_REPORT.md) · [English](KNOWN_LIMITATIONS.en.md)
