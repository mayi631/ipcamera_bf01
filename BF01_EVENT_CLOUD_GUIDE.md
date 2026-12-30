# BF01 上电事件、云上传与 APP 直播

## 交付边界

这次集成的是生产程序，不是独立协议工具。客户烧录完整固件后，由启动脚本自动拉起相机和 Wi-Fi 服务，APP 经 Wi-Fi 协议修改策略、开启/关闭直播，不要求客户连接 ADB 或输入命令。

主控通信与验收依据 `WIFI模块通讯/主控联调测试例子.md`、`WIFI模块通讯/主控与WIFI属性联动协议.md`。昆仑平台文档仅用于主控调用云端 HTTP 接口，不能替代主控与 Wi-Fi 的实机验收。

**目前仍为候选固件，不是已经完整验收的客户发布固件。** 独立诊断的 KLF1 图片显示与同事件视频播放已由用户确认；正式固件上电自动拍录上传、模型类别映射及下文实机验收仍需分别确认。

## 上电事件

- 小核以 500 ms 为目标间隔采集三帧，逐帧保留与 JPEG 同 PTS 的 RGB 输入。小核 AI IPC 已升为 v2，部署时必须同时更新 `yoc.bin` 和含 `/app/ipcamera` 的 rootfs。
- `ai_detect_switch=true`：三帧各做一次推理，至少两帧判鸟才保存照片并续录。拒绝/错误不上传；相机控制服务仍可响应直播。
- `ai_detect_switch=false`：走原有 bypass 协议释放 AI 资源，不运行模型，直接保存并排队上传。
- 三张 JPG 在续录前作为一个 `image.upload.json` 入队，和 MP4 共用 `eventId`。AI 开启时，当前联调版（`solutions/ipcamera/include/app_ipcam_event.h` 中 `BF01_REQUIRE_CLOUD_SPECIES=0`）在三张图片全部上传、合并 HTTP report 业务成功且录像录完后发布 MP4，创建 `cloud_video.upload.json`。仅 PUT 成功或 Wi-Fi ACK 不放行。联调期间仍处理 `bird_result`，但不以其结果决定是否上传。
- 将开关改为 `1` 并重新编译恢复正式模式：还需同事件具体鸟种确认，否定结果会丢弃缓存。两种模式下，入队后 120 秒仍未满足条件则清理录像缓存。决策记录位于 `/run/ipcamera-ai/bird-<eventId>.json`；回传扩展见 `WIFI模块通讯/主控与WIFI属性联动协议.md` 第 6.1 节。
- 默认录像 10 秒。支持 APP `pir_record_dur=0/10/20/30`；0 仅上传照片，不生成 MP4。`-1` 的 AI 动态时长缺少业务定义，返回非成功，不假装已经实现。
- 事件时间由首张照片 PTS 与当前媒体 PTS 的差值映射至 Linux 时间。时钟未同步时，仅能在同一次 Linux 启动内恢复时间；跨启动且没有可信时间的任务暂停待核对，不伪造时间。
- SD 未就绪沿用现有等待与缓存机制，不改成重新拍照。只为本次完整非空媒体生成 `.upload.json`，不扫描历史照片补造事件。

## 上传任务暂停与恢复

- 历史任务已经 PUT 但缺少原密文 `uploadedSha256`，或视频缺少有效实测 `videoDuration` 时，先做本地检查，不再先发送 `file/upload`、再反复发送 `file/done` 失败通知。
- `uploading` / `put_uncertain` 的云端写入结果不确定，以及跨启动无法恢复真实事件时间的任务，同样暂停待核对，不自动重传、不伪造事件时间。
- 暂停以原上传清单中的 `reconciliationRequired` 原因字符串持久化，保留原 `state`、`eventId`、`fileId`、媒体路径及错误码，不改成 `done` 或 `pending`。后续扫描和重新启动均跳过该任务，不重复发送阶段通知或覆盖相同状态。
- 暂停不是上传成功，也不是自动修复了旧对象。需先核对云端对象及原密文摘要、真实录像时长或事件时间；只有核对完成并明确选择正确恢复阶段后，维护流程才能清除该标记恢复处理。单独补字段不会自动解除暂停；不能用明文摘要冒充原密文摘要。
- 正常新事件、等待 HTTP 凭证、同一次启动内等待校时，以及网络或云端临时失败仍走原有重试；暂停只针对上述不可安全自动恢复的任务，不改变 AI 门控、抓拍或直播策略。

## 持久策略与类别映射

实际支持并持久保存的字段：

| APP 协议字段 | 作用 |
| --- | --- |
| `ai_detect_switch` | 下一次上电事件是否做识别，不追溯已完成的门控 |
| `bird_detect_switch` | 识别为 bird 时的报警推送标记 |
| `squirrel_detect_switch` | 识别为 squirrel 时的报警推送标记 |
| `other_detect_switch` | 识别为 other 时的报警推送标记 |
| `pir_record_dur` | 下一次事件录像时长 |

策略目录按真实挂载选择：存在独立 `/mnt/cfg` 挂载时使用 `/mnt/cfg/ipcamera`；没有 CFG 分区的 BF01 使用已挂载的 `/mnt/data/ipcamera-config`。不能仅凭根文件系统中存在空的 `/mnt/cfg` 目录就向其中写入。目标分区未挂载或只读时拒绝写入，不悄悄切换到另一份配置；目录权限 0700，拒绝符号链接。`capture.ini`、`boot_ai.ini`、`cloud.ini` 与 `event-policy.json` 共用此规则，缺少运行时配置才回退到程序同目录的工厂配置。策略执行锁、文件同步、重命名、目录同步，文件权限 0600；相同值不重复写 flash。写入失败不会回 ACK0。没有已保存 AI 策略时，仍使用现有 `capture.ini` 的工厂 AI 开关。

事件开始时固定报警策略快照，上传中途收到设置不会改变已拍事件的含义。AI 关闭的事件当前约定 `detectType=other, alarm=false`，仍上传媒体；需要真实 APP/云端确认这一约定。

模型目前有 class 0/1，2026-11-12用户确认 class 0 为鸟类，已在源码资源 `resource/preview/cloud.ini` 固化为 `bird`。class 1 标签仍待确认，不猜成 squirrel；相关模型边界见 `BF01_BOOT_AI_GUIDE.md`。工厂配置如下，随固件打包：

```ini
[cloud]
class_0 = bird
class_1 =
```

允许映射为 `bird`、`squirrel`、`other`。保留空值时，AI 通过的文件显示 `waiting_class_mapping`，不上传错误标签。按上述目录规则选择的运行时 `cloud.ini` 优先于程序同目录工厂配置；客户正常使用不需要编辑配置。

已有 Wi-Fi 服务仍保留其历史上对其他未实现属性的 deferred 策略。这次仅落实上述字段，不能把全量 `set` ACK0 宣称为所有属性都已有真实执行后端。

## 上传执行链

`ipcamera --wifi-service` 内有一个上传工作线程；正常启动脚本自动启动它。SDIO 的实际消费、事务 ID 分配、分片收发仍由原 Wi-Fi 主线程独占，上传线程不另开 SDIO 消费者。

1. 等待正常全量属性握手、上报确认和当前有效 `http` 凭证；不从诊断日志导入凭证。
2. POST `files/uploads/prepare`，对同一份明文执行 HMAC-SHA256 签名及 AES-256-GCM 加密；保存返回的单文件上传信息。
3. 经主线程发送 `file/prepare` 并等待 Wi-Fi ACK0。
4. 按返回地址、请求头执行 PUT，不携带设备 Bearer token。`enc=true` 时流式加密，内存不装入整段录像，不另落加密文件。
5. PUT 完整 2xx 后保存上传字节数，发送 `file/upload` 并等待 ACK0。
6. 图片按拍摄顺序逐个执行步骤 2–5，保存已完成的 `uploadedImages`，再一次 POST `files/uploads/report` 携带三项 `files`；视频单独上报。业务 `code=200` 后按文件发送 `file/done,result=0`，Wi-Fi 全部确认后任务才是 `done`。

文件加密按 `sparrow` 的 `file_upload.c`、`FileUtil.java` 和《文件加密上传与下载解密方案》实现为 `KLF1(4B) + version(1B=1) + alg(1B=1) + ivLength(1B=12) + IV(12B) + ciphertext + tag(16B)`，固定前缀为 `4B 4C 46 31 01 01 0C`。使用 prepare 返回的 Base64 `fileEncryptKey` 解码后的 32 字节密钥，AES-256-GCM，无 AAD；文件本体不做 Base64，上传长度和 report 的 `fileSize` 为明文长度加 35。prepare/report 的 JSON 加密仍为 `Base64(IV + ciphertext + tag)`，不加 `KLF1`。旧实现文件缺少 7 字节头，与该解密器不兼容。**必须用真实上传后的解密与播放确认，不能以本机互解或 PUT/report 成功作为云端解密通过**。

2026-11-11 KLF1 修复后，两张既有鹦鹉测试图按新格式完成独立客户端 prepare/PUT/report，均为 HTTP200 且 report 业务成功；本地 C 加密/独立解密回归与 ARM 编译安装通过。用户随后确认图片在APP消息中心可见。录像由板端临时程序复用当前生产HTTP/加密源码实测，prepare/PUT/report成功；实际发送1231507字节，捕获密文独立解密与原片一致，完整解码通过，APP视频播放仍待确认。证据见 `out/bf01-klf1-bird-retest-20261111-1612/RESULT.md` 和 `out/bf01-klf1-video-test-20261111-1615/RESULT.md`。正式生产服务仍运行旧程序，录像测试未发送SDIO file阶段通知，不能据此认定新固件自动上传已验收。

随后平台要求图视频使用同一 `eventId`。16:37 独立诊断将两张鹦鹉图和既有录像关联为 `cb6e2b8e80aa5c56`，共用 `eventTime=1794386272059`，三次 PUT 及两次 report 成功，用户确认 APP 正常。该轮为人工关联测试材料，不是模型识别或固件自动拍摄，证据见 `out/bf01-linked-media-test-20261111-1635/RESULT.md`。正式链路已经在一次 `app_event_begin()` 后，把同一事件分别交给 `app_event_media(..., "image", ...)` 和 `app_event_media(..., "cloud_video", ...)`，不需要为录像另造事件 ID。

任务保存在 `/mnt/sd/.capture/task_*/*.upload.json`，只接受指向 `/mnt/sd/DCIM/` 的完整媒体，校验源大小。上传线程只处理当前 Linux 启动的 `bootId` 任务；上一次启动遗留的照片、录像和清单保留在 SD 卡，但不会自动上传。当前启动内的普通错误、`uploading` 和 `put_uncertain` 都回到 `pending`，后续轮询允许从文件头重新 PUT；这不是字节级断点续传。401 请求复用现有凭证刷新调度，不把 OSS 的 403 当设备 token 过期。

2026-11-12 实测云端新增必填校验：图片和视频 report 的 `files[].sha256` 必填，视频还要求 `files[].duration`（秒）。参考旧文档将两者列为可选，主控属性联动协议原字段清单也未列出，不能把这次 HTTP200 当业务成功。生产程序在 PUT 时流式计算实际上传包体的 SHA-256（加密时包括KLF1头、随机IV、密文和Tag），成功后以 `uploadedSha256` 与 uploaded 状态一起持久化，report 原样携带；不计算原始JPG/MP4摘要冒充密文摘要。录像完成时把实测 `recorded_ms / 1000` 保存为 `videoDuration`，视频 report 的 duration 来自它，不使用配置时长替代。

旧版本已PUT成功但没有保存摘要的对象，不能用当前源文件或新随机IV重建原密文摘要。此类任务保留uploaded及原fileId/eventId，停止无效report并提示 `uploaded_hash_requires_reconciliation`；视频缺少有效实测时长时提示 `uploaded_duration_requires_reconciliation`。不得自动回pending重PUT或编造摘要/时长，需平台提供原对象摘要、可验证的读取接口或明确的兼容方案。新固件的新任务不需要客户命令。report业务拒绝时日志保留实际请求及业务响应，不再只有errno121。实际兼容修复及独立真实云验证见 `out/bf01-report-fix-20261112-1433/RESULT.md`，不能将独立验证替代新固件冷启动验收。

断电/连接中断后，重启会按新的 `bootId` 跳过旧启动任务，不会盲目重传旧照片或录像；旧任务仍保留，便于人工核对。若进程在同一次启动内恢复，`uploading`/`put_uncertain` 会回到 `pending` 并从文件头重传，允许当前启动内的失败重试。当前协议没有字节级续传接口；report 重试沿用同一个 eventId/fileId，其幂等性仍需云端验收确认。

### SD 卡目录同步与只读保护（2026-11-12）

存储服务自动以 `dirsync` 挂载 VFAT；已有同卡可写挂载缺少此选项时，等待没有存储使用者后补齐，再发布 `ready`。不会将已只读的卡强制改回可写，也不对整张卡使用 `sync` 逐次同步视频数据。客户烧录成套固件后由生产服务完成，不需要敲挂载命令。

原因是上传任务通过临时文件、文件 `fsync`、覆盖 `rename`、父目录 `fsync` 更新。异步 VFAT 中，覆盖重命名释放旧文件簇与新目录项落盘存在先后窗口，事后的父目录同步不能保护此前掉电；`dirsync` 使内核同步新目录项后再继续释放旧文件。2026-11-12 的实卡发现历史清单 `task_nwhtrb/cloud_video.upload.json` 仍引用簇151638，而两份 FAT 都将它标为空闲；上传线程替换旧清单时触发 `fat_free_clusters: deleting FAT entry beyond EOF`，内核保护转只读。隔离镜像在上述窗口复现相同断链，启用 `dirsync` 后同一故障点检查不再断链。首次损坏的具体断电时刻没有持久日志，不能据此宣称所有介质/供电因素都已排除。

上传任务进入处理前检查真实挂载只读状态；只读时不发起云端处理，也不反复改写清单错误状态。只有当前启动的任务允许失败后回到 `pending`，旧启动任务不自动处理。仍可能存在检查后才发生介质错误的情况，后续实际写入错误仍必须处理。已损坏的卡需先备份、停止读写、卸载后离线修复，不能用重挂载或格式化掩盖问题。

本轮已备份所有已分配簇及该异常簇，离线修复原卡后 `fsck -n` 返回0，真实挂载为 `rw,dirsync`，临时文件50次写入/替换/同步/读回测试通过。细节与原始证据见 `out/bf01-sd-fix-20261112/RESULT.md`。FAT不是日志文件系统，本次修复不能保证任意硬断电绝不损坏；新整包烧录后的冷启动、真实云上传及断电长稳仍需单独验收。

TLS 最低 1.2，校验证书链及主机名/IP；随固件带公开 CA 证书，不关闭证书校验。返回的上传 URL、文件密钥等会随 prepared 任务保留，请按设备敏感数据保护 SD 和诊断目录。

## APP 直播开关

- 复用既有 `stream start/stop`，不新增客户命令行操作。当前推流后端只支持 RTSP，RTMP/GB28181 不能宣称支持。
- 合法 start 先置 `/run/ipcamera-wifi/live-mode`，取消正在执行的本次拍照/录像，释放小核缓存，等待拍摄线程和手动 JPEG 编码退出，然后才启动推流；过渡中回 ACK2，不把收到命令当推流成功。
- 取消时仅删除本次任务的照片、MP4/part 和上传清单，不删除历史文件；直播期间阻止手动 JPEG 落盘并暂停上传工作线程。
- stop 等待真实推流停止后解除直播标志。不补拍刚刚丢弃的上电事件，已保存的旧事件可继续上传。
- 直播 URL/会话不持久到 flash；重启后的直播需要 APP/云端下发新的有效会话。运行时推流失败仍保留直播模式，不擅自回退到落盘录像。
- 在有效 `expireTime` 内，取帧超时、TCP 超时/断开和暂时不可达会触发有界退避重连（500ms 起、上限5s），保留原 streamId/URL，但销毁旧媒体读取器并请求新的 IDR；只有新连接实际发送完整帧后才重新进入 pushing。重连等待状态为 starting，状态中的 reconnects 记录次数，不把等待当作推流成功。
- stop 会取消重连等待，凭证过期或永久协议/配置错误停止重试。重连机制解决主控暂时失败后永久停流的缺陷，不代表无线链路丢包已经修复；RTP、RTCP、取帧和关键帧重同步分别输出失败阶段，必须配合真实抓包继续确认链路责任边界。
- 异常退出中止旧 TCP 连接，丢弃其未确认发送积压，避免后台继续重传旧媒体占用重连链路；正常 stop 保留 RTSP TEARDOWN。部分帧发送失败后不在旧字节流继续追加新帧。
- 后续针对“无PHY报错仍反复断流”的修正：RTP分片分别受2秒发送等待限制，整帧仍有5秒硬上限，避免将持续推进的大IDR误判为整帧2秒故障。RTSP握手超时不变；TCP发送缓冲请求32KiB并启用TCP_NODELAY，限制积压，不修改码率或主/子码流选择。
- 发送前使用CVI_SYS_GetCurPTS与编码帧同源时钟比较，缓存帧年龄超过500ms时丢弃，并等待新IDR恢复；不能丢弃P帧后继续发送依赖它的后续P帧。这个阈值约束主控编码缓存，不等于端到端延迟小于500ms，平台和APP缓冲还需实测。

## 固件集成

必须成套包含以下内容，不可只替换 Linux 应用：

- Linux `ipcamera`、相机参数、AI 模型及配置、`cloud.ini`、公开 CA、匹配 ARM ABI 的 `libssl.so.1.1`/`libcrypto.so.1.1`。
- 现有匹配内核的 Wi-Fi 驱动、`atbm_wifi_ctl`、`bf01-wifi`、`bf01-sdio-up.sh`；不能换回旧驱动。
- `auto.sh` 监督进程：单实例、自动恢复 Wi-Fi 服务和相机；同一 Linux 启动内相机异常重启使用控制/直播模式，避免重复制造上电事件。
- 可选 system 分区安装入口 `S99zpreview`；data 分区部署继续使用 SDK 的正常 auto.sh 启动链。`boot.mode=off` 仅表示不开本地 AP/STA 预览，不会关闭 SDIO 生产服务。
- 小核 `bf01_boot_capture.c/.h` 同步更新：首帧 AI 输入及 `BF01_BURST_DISCARD` 命令。源码位于相邻 `bf01_bsp/cvi_alios/solutions/fastboot/customization/cv1815ja_bf01_spinand/src/`，经 SDK 符号链接参与构建。

开发侧按原工程流程构建 Linux 应用、小核，再执行 install 和完整固件打包；这些是研发/工厂步骤，不是客户操作。`build/install.mk` 和 `scripts/install-preview.sh` 已纳入新增配置、CA 和动态库，缺件时拒绝安装。`build_cvitek.sh pack_data` 会重建 SDK 的 data 暂存目录，执行前应保存已有暂存产物。

### KLF1 正式固件候选包（2026-11-11 16:55）

- 重新编译安装生产程序；`out/ipcamera/ipcamera`、`install/ipcamera` 与 SDK `data/ipcamera` 一致，MD5 为 `67806baf64f7ccf6fb92bb748efb5fac`。图片和视频均走生产 `bf_cloud_put()` 的 KLF1 加密，不依赖诊断客户端。
- 对真实事件清单生成与上传状态机做模拟回归，验证图视频 report 中的同一 `params.eventId/eventTime`，以及 ACK2 阻止上传、report 重试不重复 PUT、未知模型映射阻止上传；KLF1/HTTP 本地 ASan/UBSan 回归通过。模拟结果不计为实机业务通过。
- 使用当前 SDK 配置和既有配套镜像，仅重建 DATA，再打包 `../install/soc_cv1815ja_bf01_spinand/upgrade.zip`。没有运行 defconfig 或清空 data 暂存；`build/.config` SHA256 保持 `053240b37277523a8041be3fba768a8b16b7b7277f0d5c759b188118e37a3b17`。
- DATA 镜像 `../install/soc_cv1815ja_bf01_spinand/data.spinand` SHA256 为 `b48fdf77f5ddeb71ba423427dad2454d423027362f1b57b1deefe765bd68ebf3`；升级包 SHA256 为 `1e39a35017af06330d1fa0d70791e46f5e915e13a8810cec7e50071f286cae9a`。完整升级会涉及多个分区及工厂 DATA，不能当作保留客户运行时配置的应用更新操作。
- 板端先停止生产进程，备份旧程序并原子替换为包内同版本应用，未替换驱动、客户配置或凭证。用户已通过 APP 关闭 AI，持久策略实读 `ai_detect_switch=false`；未用后台改配置绕过 AI。
- 板端应用部署不等于完整镜像烧录验收。需彻底断电再上电，确认新进程、真实首图/录像、同事件双上传及 APP 表现；不使用已知会出现 SDIO 初始化异常的软重启替代冷启动。证据目录 `out/bf01-firmware-flow-20261111-1645/`。

### 直播中断恢复历史候选包（2026-11-11 晚间，已由下节替代）

- Linux 应用 MD5 为 `2bea1300a75960555930910ea6c29cac`，已同步到项目 out/install、SDK data 暂存与板端相机/Wi-Fi 两个运行进程；驱动 MD5 仍为 `06220a534f736bcaa7363e52ee2c86f5`，未热重载或替换。
- DATA 镜像 SHA256 为 `1fa7a5b925a0ed07cba342e1413b40381dafc8b951745e6f3a6297db3b6cf1fa`；`../install/soc_cv1815ja_bf01_spinand/upgrade.zip` SHA256 为 `245de78a0d8ef5bed941e92fd53e64d24bf0805061c0d756e139297803babcf4`。仍使用既有 SDK 配置和配套镜像，未运行 defconfig 或清空 data 暂存。
- 本地 ASan/UBSan 覆盖瞬时超时/断开重连、重新请求 IDR、stop 取消等待、凭证过期、永久错误不重试、连续拒绝连接的退避上限，以及真实 TCP 异常关闭和发送队列饱和的2秒超时。模拟故障和本地 socket 测试不代表实机 APP 验收通过。
- 实机已重新收到真实 start 并进入 pushing，旧版故障抓包及新版本分阶段日志确认存在媒体发送超时；串口另有低 RSSI 与 PHY Reset。无线链路丢包位置、APP 自动恢复和长稳仍需实测，不能标记整机问题已全部解决。证据目录 `out/bf01-live-recovery-20261111-1813/`。
- 后续实测主控已多次自动重连并继续发帧，但用户仍反馈画面卡住且延迟大，APP业务验收失败。该包不是稳定量产交付版；必须先完成无线链路对照及APP连续播放复验，不能以pushing、帧数增长或重连次数替代。

### 发送超时与缓存时效候选包（2026-11-11 19:10）

- 应用 MD5 为 `c1b173662e33ef3a16f0c59f77dcf216`，项目 out/install、SDK data 与板端相机 PID1053、Wi-Fi 服务 PID1075 的实际 executable 一致。驱动仍为 `06220a534f736bcaa7363e52ee2c86f5`；没有修改码率、画质、AI/抓拍策略或热重载驱动。19:10 仅更新应用并由既有 auto.sh 启动，不等于该包已重新烧录、冷启动验收。
- 当前故障抓包中，旧版58648连接发送2853964字节，没有观察到相同序号/长度数据段重复或服务端零窗口/RST，ACK在主控关闭前仍持续推进。结合实际 `frame_bytes=180010 elapsed_ms=2000 errno=110` 日志与本地旧/新版对照测试，确认整帧共用2秒截止时间会误杀仍在推进的大帧发送；不能据此宣称无线链路和平台绝无其他问题。
- 已将RTP分片发送等待与整帧截止分开：分片2秒、整帧5秒；限制TCP发送缓存并跳过超过500ms的编码缓存帧，等待新IDR恢复，不发送缺失依赖的P帧。详见本节前直播规则。
- 本地 ASan/UBSan、ARM编译通过。150000字节慢读测试中旧版在2000ms超时，新版在2494ms发送完成；完全饱和仍在约2秒超时，持续慢读超过上限仍在5000ms超时。离线重组实机58728连接，446帧1920×1080 H264经ffmpeg解码没有报错；这些都不是APP端验收。
- DATA镜像 `../install/soc_cv1815ja_bf01_spinand/data.spinand` SHA256 为 `1175b237f3e9681c8927869f2e846df4308115432142d00384a9615790f2f430`；同目录 `upgrade.zip` SHA256 为 `2d0a1628f0a1d3a8ac6e385995f687f8d4d2c2f457f4eaa4179b1798787c495b`。使用既有SDK配置，仍是涉及工厂DATA的完整包，不是保留客户配置的应用OTA。
- 实机19:13:43重新开播后仍发生一次约2秒未见ACK的媒体发送超时，已自动重连；缓存过期/丢帧恢复日志仍存在，不能报告零卡顿。19:18:42—19:19:56两次实读 frames3191→4332、reconnects保持1、TCP发送队列均为0，只证明该采样窗口主控继续发送。之后ADB连接不稳定，COM9被占用；新版服务trace=0，协议日志只有元数据，完整SDIO原文缺失，不能将未记录的payload写成空串。APP画面、端到端延迟、长稳及整包烧录复验均未完成。证据在 `out/bf01-live-progress-20261111-1910/RESULT.md`。
- 19:24 ADB恢复后实读为另一启动ID `cf454c6d-b9c7-4537-9271-1985a27df3b7`；19:25相机174/Wi-Fi服务413均自动加载上述新版，握手http_usable=true。只判应用随启动入口自动加载通过，不把新启动idle/frames0算作直播通过；尚需实际APP开播。不推测设备重启原因，也不声称已完整重新烧录镜像。

### RTCP 时间映射阶段包（2026-11-11 19:43，已由下节替代）

- 本轮另外确认了独立于发送超时的主控协议缺陷：旧SR将发送完成时的NTP与最后一帧的采集RTP时间戳配对。发送延迟变化时，RTP本身即使递增，NTP/RTP映射仍会跳变。旧实机58728连接的相邻SR映射偏移从+3373.990ms变为+169.118ms，回跳约3204.872ms；58726连接曾产生+4599.922ms偏移。可能影响平台/播放端排程，但尚不能把它写成所有APP冻结的唯一原因。
- 发布器增加一次性采样时钟锚点，SR的NTP与RTP均按同一单调时钟时刻推算，不再把最后发送帧的旧RTP时间戳与当前NTP拼在一起，也不受后续RTC校时跳变影响。实际帧的RTP时间戳仍取编码PTS，未修改帧率、码率、驱动、AI或拍录策略。
- 初次试运行 `7cb93a81aa1ed6189cd6b39792b5ef31` 暴露首帧PTS领先采样值时过严的EINVAL拒绝，已撤下并修正，补充了正/负时间差、32位时间戳回绕和无符号下溢测试；不能将该失败轮算成通过。
- 最终应用MD5 `44e590db49a7fa00cd7086865642577b`，19:43部署到板端，相机867/Wi-Fi服务892实际exe一致；驱动MD5仍为 `06220a534f736bcaa7363e52ee2c86f5`。项目out/install与SDK data已同步，完整包仍待重新烧录验收。DATA SHA256为 `28a32c3f6950757593bb016bec8e36247d7616ffe27a245a1a90de0ccde987fd`；同目录upgrade.zip SHA256为 `a6e3baa1a854ae9872bd880d56d882f51d9d4a34f5e77e43be01613939b6bc8f`。
- ASan/UBSan对照测试：旧SR把5秒实际时间错误配成1秒媒体时间；新SR对应450000个90kHz时钟刻度，映射误差0；RTC前跳、首帧领先采样点、重连/取消及发送超时边界均通过。实机新包真实start id13/15为ACK2后ACK0，中间真实stop id14完成；两段抓包共672帧，RTP连续，无服务端RST/零窗口，SR映射相对偏移最大约0.020ms。不能用这些替代APP画面验收。
- 本轮启用板端诊断标志 `/mnt/data/ipcamera-wifi/trace-full`，保留完整实收报文、URL及令牌，未写入SDK工厂data。COM9仍被占用；19:45后ADB间歇不可用，APP是否仍卡住需按确切时间对照。用户已确认期间有手动重启，不将不同启动ID推测成看门狗故障。完整证据与未完成项见 `out/bf01-live-clock-20261111-1929/RESULT.md`。

### 编码时钟锚点候选包（2026-11-11 19:54，当前版本）

- 在上述SR修正之后，进一步实读到编码PTS与Linux CVI_SYS_GetCurPTS不共相位：同一轮首帧63225062us、采样61993017us，差约1.232秒。不能把两者数值直接当作同一相位的媒体时钟，否则即便SR映射不跳，仍可能引入固定播放时间偏移。
- 当前版本在RTSP握手前，以首个实际编码帧PTS及其被接收时的本机时间建立一次性时钟锚点，之后按单调时间推算SR。握手耗时不算进媒体的时钟偏移，不再用Linux PTS假定RTOS编码PTS相位；不宣称该接收时刻等于精确曝光UTC，也不保证APP端延迟上限。
- 当前应用MD5 `6c6f136c8ac725676ebc989e2d456e50`，项目out/install、SDK data与板端相机765/Wi-Fi服务790实际exe已一致，驱动未变。DATA SHA256 `77d3c62276f938a01c0bc3d134d5e10a35270dc84fa53f8be96ddd369ffd2bbc`；同目录upgrade.zip SHA256 `980bd8559beef6d0e525471abf042452fb3e54a95d44a121048dc6a0adde631e`。
- 本地ASan/UBSan新增覆盖握手前锚点及模拟2秒握手延迟，现有重连/缓存/取消和发送超时测试通过。19:55:50实读新版仍idle、frames0，尚未收到本版本真实开播；上节阶段包的672帧及0.020ms结果不冒充本版本APP验收。等待APP实际开播后继续复核，证据和版本阶段划分见同一RESULT文件。
- 2026-11-12重新烧录后复核：实际相机175/Wi-Fi服务341的exe均为上述6c6版本，已自动启动。08:48:02开播后至09:00:01持续pushing、10803帧、重连0/错误0；本轮41.154秒抓包解析616帧，RTP序号连续、时间戳无回退，8个SR相对映射漂移不超过0.008ms。仍待APP画面/延迟确认；本次AI首帧门控未通过、历史上传待办未全部完成，SD有未正常卸载告警但仍rw，不能升级为固件全功能通过。串口占用且完整SDIO正文未录，原始证据和分类限制见 `out/bf01-reflash-20261112-0851/RESULT.md`。

### 首轮就绪启动优化（2026-11-12，历史候选，冷启动失败）

- 固件默认取消首次 SDIO 探测前的 45 秒固定等待。启动脚本立即检查目标 `007a:6011` SDIO function，未出现时有界重扫/轮询，出现即加载既有驱动；WSM/控制接口未真正可用则明确失败并等待 supervisor 下轮检查，不自动热重载，也不伪造就绪。
- 网络 watcher 启动后立即启动生产协议服务，Linux 地址/路由/DNS 在后台同步，不再先阻塞等待联网；后台校时等网络就绪后优先使用已有快速 TCP 时间路径，失败才尝试 NTP。网络晚到或校时失败自动再次尝试，客户无需敲命令；有效时间不覆盖，原 report 确认、凭证有效期及 HTTP 时间门禁保留。
- 仅修改启动脚本，不修改应用/驱动二进制、AI识别、抓拍或直播编码策略。原45秒路径实机记录与新流程隔离测试分开，新流程的真实上电耗时、完整握手及APP直播仍需整机断电重启后复验，不能按脚本改动承诺固定秒数或整体通过。
- 最终22项隔离软件检查、语法、正式install、DATA/ZIP及META摘要一致性检查通过；两个启动脚本已持久化更新到板端，没有重启现有服务。候选DATA SHA256 `6dd8125c3031bbd3d54187b481da71b4a5176f12197674ad12c362658b62933c`，upgrade.zip SHA256 `ef5ffc95bce96735142217f632665a0e22481c794a5c16676976eff60cbfbc5f`。整包保留SDK已有08:36 ROOTFS镜像，其与较旧ZIP的差异并非本轮重建。新启动路径尚未冷启动验收，完整变更、现场状态与限制见 `out/bf01-startup-opt-20261112/RESULT.md`。

### SDIO 已加载但无 wlan0（2026-11-12，历史60秒候选，冷启动失败）

- 首轮优化后的真实冷启动未通过：boot ID `676ae3ba-6add-4d04-9e98-0b97063863a0`，uptime 4.27 秒开始 WSM 等待、16.70 秒超时，probe 返回 `-110`。模块仍在 `/proc/modules`，但 SDIO function 未成功绑定、没有 `wlan0`；后续重复 start 不会自动重做失败的 probe。首轮22项隔离检查不代表这次硬件启动通过。
- 当前候选保留立即枚举/加载，将 Linux/RHEA/SDIO 的 WSM 等待从约300轮改成真实 jiffies 60秒上限，睡眠轮询、收到真实通知立即继续。helper 明确检查 driver binding，失败时不调用原生控制接口、不启动 watcher/协议、不热重载。应用、AI门控、抓拍和直播策略不变。
- 当前只能确认旧等待过早退出和失败后不重试的机制；串口 COM9 被占用，模组本次真实软件就绪时间及是否会补发 WSM 尚无证据。延长等待是待冷启动验证的候选，不宣称已解决全部硬件时序。若新窗口仍无通知，须同步模组启动日志继续追查，不盲写寄存器或重置CPU。证据、测试、产物及部署状态见 `out/bf01-early-sdio-20261112/RESULT.md`。

### 驱动常驻、后台反复握手（2026-11-12，最新候选）

- 上述60秒候选真实冷启动仍失败：boot ID `c5888379-7127-4617-9e63-36f4c86c8e0c`，4.15秒进入等待，25.9秒CMD53开始超时，实读CMD52 `IOEx=0x00 IORx=0x00 IF=0x00`，64.15秒窗口到期，67.20秒probe退出。不能将其写成已解决，也不能继续仅延长等待。
- 按新要求改成驱动先绑定、后台独占worker握手。每轮先检查当前总线配置，必要时用内核既有SDIO通信恢复接口恢复宽度，再启用function和块大小，走原生WSM；最新通知窗口1秒，失败释放本轮线程、工作队列、命令/帧缓存，清理完成1秒后再试。总线操作和清理另有耗时，不代表整轮严格2秒。真实成功后才发布控制后端、标记ready，不再重复握手干扰业务。移除/关机取消worker，握手中不进入休眠路径，不反复卸载驱动或重置CPU。
- helper读取真实 `bf01_startup_state`，ready后仍核对网卡和原生控制接口，再启动联网watcher、正式协议及自动校时；60秒脚本等待到期只结束本轮检查，后台重试不会停止。未知、空或消失的状态均不当成功。AI门控、抓拍、录像及直播策略不变。
- BF01正式make install同步构建带补丁的新ko，并安装到项目install/SDK DATA，避免下次正常编译打包又带回旧驱动。固件交付不依赖客户命令。软件验证、真实取证与新候选待验边界见 `out/bf01-sdio-retry-20261112/RESULT.md`。
- 后台重握手首轮真实冷启已恢复：boot ID `6792dec0-3776-4c2e-80fd-ebb10680a329`，第5轮恢复SDIO配置后50ms收到WSM，uptime75.61秒ready，随后wlan0/单个watcher/正式协议服务和自动校时启动，77.71秒UTC有效。仅此阶段ko MD5为0591ce778bcb46cf7f5f38adc47170f1；APP画面仍不能拿主控pushing代替验收。该轮发现第4轮底层控制读的嵌套重试占着总线约46秒，后续已仅对WSM未就绪阶段改为失败快速交回外层worker，握手后原重试不变；快速返回最终版仍需下一次冷启动计时，不能沿用首轮75秒结果冒充优化后成绩。

### 电池供电无 wlan0：启动恢复卡死修复（2026-11-13）

- 现场启动 ID `3c17e5ac-827e-4f23-bd0f-613e4a4db24b`，首次 CMD53 返回 `-110`，CMD52 实读 IOEx/IORx/IF 均为 0，主机仍保持 4-bit；十多分钟后 sysfs 仍是 `handshaking attempt=1 error=-115`。多次采样显示后台 worker 等待 `__mmc_claim_host`，FIFO `sdio_rx` 仍在 `mmc_wait_for_req_done`；模组串口仍输出 RSSI 与 `linux Output 5|5 slow`，不是仅凭超时推断模组未启动。
- 已定位的主控根因：控制读取失败后 RX 仍继续做 IRQ 配置 I/O，启动超时分支又获取同一 host 锁读取诊断寄存器。在当前失败状态下收包线程反复占用总线，worker 无法进入清理与下一轮握手；原 1 秒通知超时不覆盖这段锁等待。
- SDK 驱动锁存首个启动传输错误，后续 CMD53 与 IRQ 处理快速退出，RX/TX 休眠等待清理路径通过 `kthread_stop` 回收；不让线程自行退出后与资源释放竞争。控制读取失败立即释放 host；BF01 超时直接进入清理，不再额外读取超时寄存器。function 使能后再次校验位宽，失配交回外层重新准备。握手成功后的普通传输重试策略不变。
- 保留 1 秒 WSM 通知超时及失败清理完成后 1 秒重试；并非保证总线操作和清理也在 1 秒内。修改合入 BSP `0042`，应用构建增加功能检查，缺少修复时报错；客户固件自动执行，无需命令行操作。未修改 AI、拍录、直播、GPIO、低电寄存器、DDR 或内存布局。
- 原始证据、ARM 编译、ASan/UBSan 隔离故障回归与补丁重放结果保存在 `out/bf01-sdio-recovery-fix-20261113-170504/`。隔离回归通过不等于真实冷启动通过；首次卡端配置失效来自时序、模组复位还是供电仍待同步开机证据，不能宣称已查明电气根因。两种供电方式、联网校时与 APP 业务需在新驱动真正加载后分别验收。

## 配置修复与实机复验（2026-11-11）

11:12 实读用户烧录固件发现根分区 squashfs 只读、没有 CFG 分区，应用将新策略写到 `/mnt/cfg/ipcamera`，五项事件策略均报 EROFS（30）。模组持续重发 `set`，主控 ACK2，`http_usable=false`。这是主控路径选择问题，不是模组下发空设置或没有凭证。已统一修复配置目录选择，并完成 ARM 编译、隔离安装及 ASan/UBSan 配置故障测试（含无 CFG、旧 CFG 优先、只读/无挂载、锁冲突、原子写失败、重复值不重写、符号链接拒绝）。

通过 ADB 原子更新正式程序及启动脚本，**没有刷驱动或旧镜像**。板端配置修复版本 MD5 为 `bc708001f570b74b6128020502e1053f`。11:15 的 Linux 软重启复现已知 SDIO 初始化超时：CMD53 `-84`、WSM probe `-110`，不能判固件重启可靠性通过。主控当前驱动没有板级 Wi-Fi 电源复位后端；需要主控/BSP 与 Wi-Fi 方根据模组仍供电时的总线/HIF 状态共同处理，不能以自动热重载或盲写 GPIO 代替修复。

用户随后彻底断电重启，boot ID `fe5e9b0e-2852-4895-8d42-d126417902b8`。本轮实际验证：

| 项目 | 状态 | 本轮证据及责任/下一步 |
| --- | --- | --- |
| 配置修复后的自启动、事件策略保存 | 通过此轮检查 | 相机 PID174、协议服务 PID360、单个 watcher；`set id=1` 经 0x083B 收到，主控 0x003B ACK0，策略真实保存到 `/mnt/data/ipcamera-config/event-policy.json`，不是预置假值 |
| 全量上报及凭证握手 | 通过此轮检查 | 主控 `report id=67` 收到 ACK0（205ms）；时钟未同步期间 http 暂回 ACK2，NTP 有效后真实 `http id=6` ACK0，交换返回空串（82ms），最终 `http_usable=true`。此结果不代表上传业务成功，也不代表 deferred 属性实际执行 |
| COM9 串口与完整双向证据 | 通过采集前置检查 | 11:14 被占用；冷启动后 11:18:32 可被动读取。保留电脑时间、原始 Base64 字节；不修补混行。SDIO 完整原文另存 wire.jsonl |
| 首次直播尝试 | 失败 | APP 实际 start 分片 id7/10/13 已收到；id13 曾 ACK0 并上报 pushing，RTSP ANNOUNCE/SETUP/RECORD 均200，随后 frames14、ETIMEDOUT110、上报 fail。当时 TCP 累计重传18，不能凭此认定单一责任方；缺少该失败时段 TCP 抓包，主控需补充精确发送阶段诊断，网络/Wi-Fi 方对照同期日志 |
| 重新进入后的同版本直播 | 通过有限时段的主控持续推流检查 | 11:23:35—11:30:07 同一进程持续 pushing，累计5866帧、约15fps、errno0，无新增超时或序号恢复日志；11:25:56—11:26:45 计数2100→2820，同期累计 TCP 重传26→30，11:30:07累计44。已采服务端200/ACK和出站码流，APP 画面与长稳仍须用户确认，不能抹去首次失败 |
| APP 直播 stop | 通过本轮功能闭环 | 11:30:12 收到0x083B `stop id=16`，停止处理中先回ACK2；主控实际上报 `idle id=88` 并获模组ACK0（101ms），同ID重试后主控ACK0，交换返回空串（45ms）。最终frames5972、errno0、liveMode=false，运行时直播标志已移除；没有为停播重启进程 |
| 插卡时零媒体落盘 | 前置未满足而未完成 | 存储实际no_card、ENODEV19。没有SD卡时未出现文件不能证明插卡后零落盘，需插卡后复验；停播不补拍已丢弃的上电事件 |
| AI通过上传、AI关闭上传、云端解密播放 | 前置未满足而未完成 | 本轮真实 AI 为 rejected、classId=-1、score0；无 SD 卡且模型标签映射未定义，未制造假事件或改门控。需真实场景、SD卡和模型类别定义 |
| 发布镜像与完整升级/断电恢复 | 前置未满足而未完成 | 此轮仅部署应用及脚本，不等于重新烧录完整固件；软重启问题尚未解决，不能交付为已验收发布版 |
| 用户排除 | 卡顿问题暂不处理 | 用户11:32前明确反馈画面卡顿，但要求先跑通流程。本轮不优化码率/网络/重传，不据此宣称播放流畅；首次直播超时和软重启故障仍保留为未解决问题 |

另外逐项复核本地云端文档，修复响应 `data` 为 AES-GCM Base64 时的解密路径（保留外层业务状态，认证失败拒绝），以及严格兼容 `code=200` 和 `code="200"`。旧 `encryptedData` 响应仍可解析。已通过本机 HTTP/TLS 与上传状态机模拟测试和 ARM 编译；**这项后续云解析修复尚未部署到上述正在直播的板端**，避免中途重启影响本轮证据。模拟测试不代表云端上传通过。

本轮完整证据在本机 `/tmp/bf01-fix-cfg-261111/`。`live-cfg-fix.pcap` 仅采入站；`live-cfg-both.pcap` 是之后25秒的双向短采样，存在采样缺口，不能用于证明全程零丢包或重建首轮超时。源码暂存区保留原样，未提交。

### 插卡后的上传准备（11:34—11:36）

用户插卡后实读为新的启动ID `d4ed1614-8e8c-4838-a3dd-f2b0484962cf`。SD卡 `/dev/mmcblk0p1` 已自动以可写vfat挂载到 `/mnt/sd`，storage ready、error0，可用30933516288字节，未格式化、未删除原文件。云响应解析修复版在Wi-Fi服务启动前原子切换，现协议服务PID372实际加载MD5 `f87423fcc0ead1d9fc27a344788a5344`，正常握手后 `http_usable=true`；相机PID173仍为本次上电已启动的配置修复版 `bc708001f570b74b6128020502e1053f`（旧inode），不得把两者写成同版整包已烧录。原程序备份在板端 `/mnt/data/ipcamera.before-cloud-fix-261111`。

当前真实AI仍开启，首帧结果rejected、classId=-1、score0，本次没有新上传清单，不能因为SD已就绪就宣称上传成功。下一步由用户在APP实际关闭AI，主控确认收到并持久化后，再经完整断电上电产生新照片/视频，验收真实prepare、PUT、report、file通知及云端可查看/播放。没有为测试改写策略文件或伪造AI通过。该轮串口、版本、存储和完整握手证据分别在 `sd-round-serial-pc.jsonl`、`sd-insert-check.log`、`sd-ready-production-check.log`、`sd-round-wire.jsonl`。

### AI 关闭后的真实冷启动上传（2026-11-11 11:42—11:50）

本轮启动 ID `8a0767f9-8677-4e2c-b6eb-5636a79c7b2f`，与上述插卡轮不同。相机 PID175、协议服务 PID343 均为云解析修复版，程序 MD5 `f87423fcc0ead1d9fc27a344788a5344`；驱动 MD5 `06220a534f736bcaa7363e52ee2c86f5` 未变，单个 watcher PID336，没有额外协议竞争消费者。wlan0 `192.168.10.147`，SD 卡已可写挂载，生产握手后 `http_usable=true`。COM9 于11:44:54起被动采集80秒，记录电脑时间及原始字节，不包含更早首次上传的串口证据；首次上传的完整双向 SDIO 原文另存。

| 项目 | 判定 | 实收结果与边界 |
| --- | --- | --- |
| AI关闭策略跨断电生效 | 通过本轮检查 | APP实际下发 `set id=9 ai_detect_switch=false` 并获ACK0；保存策略为false，工厂 `capture.ini ai_enabled=0`。首帧真实状态 `bypassed`、error0、classId=-1、forward_us0，没有伪造识别成功 |
| 事件照片、录像落盘 | 通过本轮检查 | 事件 `aa9d690f87df3bec`，任务 `/mnt/sd/.capture/task_nwhtrb`；保留既有三张连拍，只将首张264627字节 JPG与1215046字节 MP4入上传任务。MP4为HEVC 1920×1440及AAC单声道16kHz，音视频各10秒，完整视频解码无错误；JPG可读取尺寸，但探测有APP字段警告，不能写成全部媒体无警告 |
| 首张照片上传执行链 | 通过本轮后端链路检查 | prepare HTTP200、AES-GCM PUT HTTP200（264655字节）、report HTTP200；`file prepare/upload/done id=205/206/207` 均获ACK0。fileId `cdc3e7a8-3a7b-4f38-bda8-d82968545253`，清单状态done；不能据此认定APP已成功解密显示 |
| 云视频上传 | 失败，平台存储前置需修复 | `purpose=cloud_video` 的真实prepare HTTP200返回 `ipc-cloud-video.s3.amazonaws.com` 预签名URL；实际PUT HTTP404、errno121。`file id=202/203/204` 分别通知prepare、upload失败及done失败，模组ACK0只说明通知已收，不是上传成功。生产程序保留文件自动重试，不改URL、不替换为图片存储桶 |
| 视频404责任定位 | 平台侧需处理 | 11:45:39独立只读GET该桶返回HTTP404、`Code=NoSuchBucket`、`BucketName=ipc-cloud-video`、requestId `N3M6FS1KW4MXECQ6`。这是额外探测证据，不是原PUT响应体；原运行版本没有保存PUT错误响应体。请平台修复 `cloud_video` 存储配置/桶及签名目标，随后核对新prepare地址与真实PUT/report结果 |
| APP照片显示、视频解密播放 | 前置未满足而未完成 | 照片仍需APP查看确认；视频被上述404阻断，尚未到上传成功、报告和播放验收 |
| AI开启识别成功后的上传 | 前置未满足而未完成 | 仍缺真实正例和模型类别映射，不能用bypassed替代识别成功 |
| 直播卡顿优化 | 用户排除 | 按用户要求先跑流程，本轮不调整码率或网络；先前直播超时、软重启故障仍未解决 |

本轮证据：`/tmp/bf01-fix-cfg-261111/bypass-boot-check.log`、`bypass-upload-details.log`、`bypass-wire.jsonl`、`bypass-wire-latest.jsonl`、`bypass-service-latest.log`、`bypass-task/`、`bypass-serial-pc.jsonl`、`video-bucket-get.headers`、`video-bucket-get.body`、`bypass-final-check.log`。原始URL、凭证和加密密钥保留在本机证据内，不混入源码或交付包。SDIO记录保留方向、ID、通道、耗时和结果，不拼补串口混行。

本轮后续源码还修复了诊断歧义：上传状态增加purpose（单个image done不代表整件任务完成）；清单独立保存lastUploadHttpStatus，done时清零历史lastError；task.ini准确记录bypassed而不是passed；HTTP错误日志保留响应体并区分null与空串。这些后续诊断修复只生成新候选程序，**未替换上述正在运行的f874版本，未重新烧录完整镜像**。不能据此宣称视频故障已修复或固件整体已验收。

11:53:41最终只读采样补充：期间实际又收到APP `stream start id=7` 及 `stop id=8/9`，最终idle、liveMode=false。在一次视频PUT期间进入直播使请求取消，实际 `http=0 errno=125`，该文件已转为 `put_uncertain`，最终服务显示 `put_requires_reconciliation errno=115`，fileId `84feea37-0061-49ff-94ad-7560215d260d`。因此**当前已不处于404自动重试，修好桶后也不能保证此旧任务自行恢复**。没有收到HTTP结果不能推断对象一定未写入；需平台核对该fileId的对象存在性或提供幂等/查询接口，再实现安全续传，不擅自把清单改成pending重传。原文件仍保留。完整最终证据为 `bypass-final-status.log`、`bypass-wire-final.jsonl`、`bypass-video-final.upload.json`；这一段没有同期COM9采样，不能补称完整直播验收。

后续诊断候选程序MD5 `834a4ec8d9503335590c6b1cb38181dd`，ARM编译、隔离安装、ASan/UBSan上传状态测试及HTTP模拟错误体测试通过。模拟404响应体含 `BucketName=mock-only`，与真实平台证据分开，不能作为实机修复通过。

## 前期软件验证（非本轮业务验收）

软件验证（不是实机业务验收）：Linux ARM 交叉编译、小核增量编译、安装到隔离 rootfs、脚本语法检查通过。电脑模拟测试以 ASan/UBSan 运行，覆盖签名/密文互验、GCM tag 篡改拒绝、401、分块/截断响应、流式加密 PUT、取消、Bearer 隔离、证书链/主机名校验，以及上传状态恢复、ACK2 阻断、未知类别阻断。泄漏检测未启用。

实机业务验收状态：

| 项目 | 状态 | 实际请求/回复和下一步 |
| --- | --- | --- |
| ADB、当前应用/驱动、网络、竞争消费者检查 | 已完成前置检查 | ADB 可用；原应用/服务和单个 watcher 在运行；不据此判上传/直播业务通过 |
| Wi-Fi 串口前置检查 | 已完成前置检查 | 初次打开 COM9 被占用，09:50 重试后可被动读取；后续原始字节按 Base64 和电脑时间保存，不人工拼接混行。没有本轮新版上传/直播业务的串口请求及回复 |
| 新版 ARM 程序运行加载 | 独立加载检查，不是集成验收 | 仅从板端 /tmp 运行只读状态客户端；仍由旧服务执行，不代表新版上传已运行 |
| 首张识别通过/拒绝及 AI 关闭上传 | 前置未满足而未完成 | 尚未部署成套新版固件；模型标签未定义；没有本轮真实 prepare/PUT/report 的业务请求及回复。模型方给出映射，主控部署后与 APP 联测 |
| APP 直播 start/stop、期间零媒体落盘 | 前置未满足而未完成 | 本轮未发新版真实 stream 请求，无对应业务回复；需成套部署并由 APP 操作，保留 SD 文件差异和真实推流接收端证据 |
| 重启自启动、断网恢复、断电上传恢复 | 前置未满足而未完成 | 未重启/刷写，不能使用历史启动结果代替本轮验收；完整固件和可观测云端准备好后执行 |
| 用户排除 | 无 | 不能把缺少前置条件写成用户要求不测 |

原始现场证据及软件验证日志保存在本机 `/tmp/bf01-cloud-261111/`，可能包含完整凭证，不加入源码仓。所有主控协议业务仍须保存本轮双向原文、ID、0x003B/0x003C 通道、耗时和状态，区分空串/缺字段/未收到；ACK0 仅确认记录阶段，不能替代云端可查看照片、可解密播放录像和实际直播播放。
