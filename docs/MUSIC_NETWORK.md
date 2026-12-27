# v0.4.2-beta 音乐网络缓存候选

## 原因与参考实现

旧 VFS 按实际字节用单个 Reader 顺序读取，单个响应窗口可达 32 MiB。缓存是 256 KiB 的 LRU 块。预读只有一条推测性 Reader，先读下一首开头，再读当前曲。前台开始读时，后台的取消回调会关闭正在读取的请求，清空 Reader 的响应并重新打开。即使正在预读同一段，解码器也要独立读。晚高峰时，这会制造重复 Range 和不必要的首包等待。

对照了 Yaoplayer 的 quark_share_ranges.py、service.py、network-media.lua、quark-range.json 和网络连接日志。balanced 和 high-throughput 的基础分片分别为 2 MiB 和 4 MiB。high-stable 把连续可读水位和乱序等待字节分开计量，只抢救阻挡当前读取的段。foo_quark 采用共享中的任务、短首块、顺序窗口和有限抢救，独立选择音乐场景参数。《MPV 网络蓝光原盘 ISO 稳定播放方案》的 Range、固定块 LRU 和顺序预读用于架构对照。光盘文件系统、视频时间轴映射、代理进程和 FFmpeg 补丁没有进入组件。

## 档位和参数

| 档位 | 请求上限 | 普通后台分片 | 顺序预读 |
| --- | ---: | ---: | --- |
| original（初始默认） | 保留旧读法 | 原 Reader 32 MiB 窗口 | 原当前曲和下一曲逻辑 |
| music-balanced | 6 个批量及急读工作槽 | 2 MiB | 当前曲整首优先，下一首先准备开头，再按预算整首 |
| music-high | 12 个工作槽 | 4 MiB，检测到单流正文低于约 2 MiB/s 后回到 2 MiB | 当前和下一曲完成且预算允许时最多再准备顺序中的两首 |

新档从 3 个工作槽启动，给新的前台缺口预留 1 槽，完成任务后逐步升档，遇到抢救或限流会回退。起播和急读请求以 512 KiB 为上限，开头的正文每 64 KiB 发布到缓存，近端和普通后台请求逐个填充 256 KiB LRU 块。恢复只处理当前缺口，要求阻塞约 1.6 秒且已有至少 1 MiB 后续数据，否则等待约 3.5 秒。每个任务最多主动抢救一次，并有全局间隔。抢救使用 WinHTTP 发起新的请求，TCP 或 HTTP/2 流如何复用由系统决定。

缓存默认 512 MiB，可在原组件界面调整。这个上限限制缓存块及索引计费，工作线程各有 256 KiB 暂存，另有 WinHTTP 及宿主解码器自身的内存。当前和下一曲的源优先留在内存，超大文件以当前缺口滚动读取。CUE 同源分轨共享实际音频源的缓存，外置多文件 CUE 暂无跨文件统一预读定位。随机顺序、有效播放队列及停止于当前曲时跳过推断下一曲。顺序变化在宿主播放时间回调中重新核对。并发响应必须有一致的强 ETag，缺少校验标识时退回原读取，已建立身份后标识改变则停止并清理受影响缓存。Range 范围、响应大小、账号代际、失效续签及断流续读保留原有校验。

## 如何安装与复测

使用隔离版本的 foobar2000 2.25.8 x64。普通插件可通过组件管理器安装候选 .fb2k-component。使用 foobox 时关闭目标播放器，备份配置，使用源码目录的 scripts/install-foobox.ps1 和同一候选 DLL 更新脚本及 DLL。插件版本回退可恢复上一版本 DLL、适配脚本及独立配置备份。数据库架构仍为 v5。

在「视图 → 音乐来源 → 浏览夸克网盘 → 账户与设置 → 设置网络性能档位」输入 0、1、2，对应上表。新安装仍默认为 original，建议对照时先用 music-balanced，较大文件再试 music-high。foobox 进度条提示中显示当前整文件缓存和下一曲缓存。

在目标 profile 的 foo_quark 目录创建空文件 network-diagnostics.enabled 即可开启采样。日志写到同目录的 network-performance.jsonl，每秒一行，8 MiB 轮转到 network-performance.previous.jsonl。移除开关文件即可停止。日志记录模式、接收与交付字节速率、缓存命中字节、内存缓存占用、当前与后续曲的实际覆盖、调度活动槽数、Range 请求分布、协议、WinHTTP 主机连接句柄复用、等待与抢救，以及宿主开始指令到新曲回调耗时。连接句柄复用计数不等于 TCP 连接复用次数。读位置连续量基于实际解码器读取偏移，区别于听感时间。线上重复下载量和准确的输出设备起声时间未独立计量。

对同一歌单、同一时间段分别测三个模式。每次完全退出隔离播放器以清空内存缓存，记录冷启动、整曲及下一首进入缓存时刻。随后重复测缓存内跳转和切歌。日志只记数值及档位，不保存凭证、文件 ID、路径、歌名或临时签名。短时速度受显示采样、时间段和夸克限流影响，应比较多次。该项目不绕过服务限制。

## 回环测试复现

    .\scripts\build.ps1 -Target quark_music_download_probe -NoPackage
    python tests/music_download_bench.py build/release/quark_music_download_probe.exe
    python tests/music_download_bench.py build/release/quark_music_download_probe.exe --scenario fast --mib 40 --rolling

基准是实际异步 WinHTTP 对本机 HTTP Range 服务，使用测试专用连接入口，发布 DLL 不包含入口。分别模拟每路限速与共享总限速。生产 HTTPS 的 HTTP/2 和物理连接数量不由这个基准推断。[完整对照结果](MUSIC_NETWORK_TESTS.md)
