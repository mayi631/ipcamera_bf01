# BF01 拍照、MP4 录像与远程网络预览

## BF01 三档直播（2K 版）

本版需同时更新小核 `yoc.bin` 和 rootfs。GC4683 采用 2560×1440 WDR 30 fps，直播取全幅，不叠加时间戳。拍照、AI、开机录像统一从中央 1920×1440 区域取景。下文旧版本的 360p 和拍录配置仅作历史参考。

| Wi-Fi `stream.start` 的 `profile` | 分辨率 | GRP0 通道 | VENC / RTSP session |
| --- | --- | --- | --- |
| `QHD` | 2560×1440 | 0 | 2 |
| `FHD` / `main` | 1920×1080 | 1 | 0 |
| `HD` / `sub` | 1280×720 | 2 | 1 |

三路均为 H.264、15 fps、2000 kbps。用不同报文 `id` 和相同 `streamId`、`pushUrl` 依次请求三档，核对 `[live] publishing` 的 `channel`、`size` 和接收端解码尺寸。旧小核若无对应尺寸则返回失败，不用低分辨率冒充。冷启动还需回归三帧抓拍、AI 和 1920×1440 录像，核对小核内存与丢帧日志。

## 云端直播音频

三档云端 RTSP 推流共用原有 `stream.start` 和 `pushUrl`。视频为 `trackID=0`，音频为 `trackID=1`，同一 TCP 连接分别 SETUP。为兼容 ZLM 转 WebRTC，直播使用 G.711 A-law（PCMA / 8 kHz / 单声道 / 64 kbps，RTP PT=8）。两轨独立发送 RTP 和 RTCP，共用首帧时钟。本地 8554 预览不加音轨，MP4 录像仍用 AAC。

`mic_switch=true` 时在小核释放采音后启用 Linux MIC；关闭、配置缺失或读取失败时不上传麦克风内容，改发静音 PCMA。切换无需重进直播。采音不可用时保留视频并重试；音轨初始化或双轨协议协商失败时可退回纯视频，检查 `[live-audio]` 日志。切档、重连和停止时释放当前音频资源。提示音与采音共享音频 SDK 生命周期。

直播按每帧 PCM 读出时间减去帧时长判断积压，16 kHz 采音经重采样后每 160 个采样打包一次，正常相邻包相差 20 ms，RTP 时间戳递增 160。录像仍按累计采样数计时。

实机验收：在 APP 打开麦克风，核对两次 SETUP 和 `[live-audio] ... source=mic`，用说话和拍手检查声音及同步；直播中关、开麦克风，确认静音和恢复，再切换三档、退出重进、播放提示音。提示音播放期间和结束后检查 `/proc/audio_debug/cviteka_adc` 仍为 16000 Hz，且手机端持续有声。不能仅凭 ACK 或存在 AAC 轨判定有声。

## 直播唤醒优先

收到有效的直播 start 后，主控取消本次启动尚未完成的开机拍录和 AI 识别，直播期间暂停媒体上传。停止直播后不补拍本次已取消的任务；下次普通唤醒仍按原有 AI 和上传策略执行。

## 只读 rootfs 提前启动（2026-11-18）

BF01 当前生产入口改为 `/app/auto.sh`，运行 `/app/ipcamera -i /app/param_config.ini`。
应用、参数模板、AI 模型、动态库、证书和 Wi-Fi 辅助程序一起放入 rootfs 的 `/app`，
不能只搬 ELF 而把其依赖留在 DATA。`/app` 不写运行状态，也不保存 APP 设置。

启动顺序改为 `S00board → S09bf01 → S10auto_mount → S11bf01`。
`S09bf01` 在 DATA 挂载前启动应用监督器，`S11bf01` 根据 `early-started` 去重；
老镜像没有 `/app` 时仍可在 DATA 挂载后从原入口启动。
rootfs 模式不再等待最多 8 秒的 Wi-Fi 控制 socket，Wi-Fi 在独立分支等待 DATA 可写后启动。
本次没有改变 DATA 挂载、格式化恢复策略、分区大小、内核压缩或驱动配置。

**程序加载和早期 IPC 不再依赖 DATA，但拍录策略仍必须读取已保存的 APP 参数。**
应用先注册 RTOS 照片、视频接收端，再等待持久化配置挂载，最长 30 秒；没有挂载时不迁移、
不生成默认配置、不用工厂 AI/时长覆盖用户设置。挂载后继续使用
`/mnt/data/ipcamera-config/app-settings.json`（有 CFG 分区时仍优先 CFG）。
只读、损坏配置及挂载超时明确失败，不将其假装成默认配置成功。
因此不能把“应用进程已启动”当成“录像、AI 或直播已就绪”。

先确认 SDK 的 `build/Makefile` 已应用 BSP 提交 `3fe4c9b` 中的 `0052` 补丁；
仅同步 BSP 不会自动修改公共 build 仓库，否则 spinand 仍按 xz 打包。
本机已补齐该补丁，按 `CONFIG_ROOTFS_FORMAT_OPTIMIZATION=y` 使用 gzip。
在已同步 BF01 BSP 的 SDK 目录，同一 Bash 终端执行：

```bash
export SCENES=1
source build/envsetup_soc.sh
defconfig cv1815ja_bf01_spinand
cd ipcamera_bf01
make ipcamera
make ipcamera install
make ipcamera pack_rootfs
```

`make ipcamera install` 更新应用安装产物；`make ipcamera pack_rootfs` 会先执行安装，
再打 rootfs 和升级包，不重打 DATA（升级包仍按 SDK 规则包含已有的其他分区镜像，
不等于仅更新 rootfs 的专用升级包）。原 `make ipcamera pack_data` 仍会安装并打 rootfs、
DATA 和升级包。BSP 的 `clean_rootfs.sh` 在每次 `pack_rootfs` 时安装最新 `/app`，
缺少应用安装产物则报错，避免默默打出没有应用的早启镜像。
DATA 打包不再清空 staging 或复制整套应用，已有参数、媒体和诊断目录不会被该脚本主动删除；
但烧录 DATA 分区本身仍可能覆盖板上数据，需按升级工具的保留策略单独确认。
本次需要更新 rootfs 镜像（按 A/B 升级流程选择目标槽），只 ADB 替换 `/mnt/data/ipcamera` 不会生效。
无需为本次应用搬迁重新编译小核、内核或更改分区表。

上板后检查：

```sh
readlink /proc/$(cat /run/bf01-preview/ipcamera.pid)/exe
tr '\000' ' ' < /proc/$(cat /run/bf01-preview/ipcamera.pid)/cmdline
cat /run/bf01-preview/boot.log
grep -E 'app-startup|settings|boot-ai|production control ready' /run/bf01-preview/service.log
/app/bf01-wifi settings
```

预期路径为 `/app/ipcamera`，命令行参数为 `/app/param_config.ini`。
`boot.log` 中的监督器启动时间、`service.log` 中的 early IPC 时间和 settings 加载顺序用于核对
DATA 挂载前是否已经运行；实际耗时收益必须烧录后冷启动测量，不能由编译通过推断。
后文 `/mnt/data` 命令为旧 DATA 布局示例；新镜像的程序和脚本命令请改用 `/app`，
可写配置和 SD 媒体路径保持不变。现场调试需要替换二进制时，不要直接写只读 `/app`。

2026-11-05 新增大核优先识别门控：小核准备 640×640 帧，大核 TPU 判定通过后才允许
原拍录落盘流程继续；失败或超时停录、不落盘。当前版本以 `BF01_BOOT_AI_GUIDE.md`
中的流程、内存安全前提及 `completed` 状态为准，本文旧 `awaiting_ai` 描述保留作历史记录。

统一相机入口为编译生成的 `ipcamera`。网络预览服务运行在该进程内，默认由它启动 AP 网络辅助进程；辅助进程不再启动相机。不要另起第二个 `ipcamera`，也不需要先启动 `bf01-preview`。单实例锁拒绝重复启动，退出相机时停止所属网络辅助进程并恢复 STA。

网络控制协议只实现 live preview：沿用 BF01 已有 VENC/RTSP 码流，通过 JL25 风格控制接口返回预览地址；不增加远程拍照、录像、回放或配置类接口。应用新增启动后自动拍照、录制 MP4 并保存待识别任务的流程；原有 SIGUSR1 手动拍照入口保留。默认开机启动相机并完成本地采集，但不接管 Wi-Fi；不改 SDK 的 `S99user`、无线驱动或 GPIO。

## 开机自动采集流程

使用本次安装、打包的 `auto.sh` 后，上电由现有 SDK 启动脚本拉起唯一的 `ipcamera`：

1. 初始化既有媒体 pipeline，三路 H.264 视频编码继续运行。
2. 等待可写 SD 卡，拍摄一张 2560×1440 JPEG。
3. 照片保存成功后，从所选视频通道首个关键帧开始录制，默认 10 秒，保存为 MP4。
4. MP4 正常收尾后，将任务标记为 `awaiting_ai`，继续保持相机和预览服务运行。

当前没有本地 AI 和云端上传实现，只保存关联照片、录像的任务信息；不会自动判断识别结果或上传。默认录制通道为 0（1920×1080），通道 1 为 1280×720，通道 2 为 640×360；选择已有编码通道，不重建 pipeline。录制为 H.264 视频封装 MP4，无音频、不转码，与预览使用独立码流读取器。

此流程在每次 **应用进程启动** 时执行一次，不循环拍录；手工停止后重启应用也会生成新任务，不限于整机上电。当前不支持在正在录制的一个 MP4 内切换分辨率；设置在下一次应用启动时生效。未来 APP 可复用配置接口，远程 APP 设置协议尚未接入。

### SD 卡与输出

请插入可用的 FAT32/vfat SD 卡。拍录申请空间时保留 16 MiB 余量，空间不足时优先回收最早的设备录像，详见 [SD 卡循环覆盖](SD_CARD.md#录像循环覆盖)。独立模块 `app_ipcam_storage.c` 在相机运行期间持续监测，不再依赖开机采集线程：优先接收内核 uevent，同时每 500 毫秒轮询 sysfs 的 `SD` 类型和挂载状态。将第一分区（无第一分区时尝试整卡）以 vfat 挂载到 `/mnt/sd`；不格式化、不执行自动 fsck、不挂载 eMMC/SDIO、不接管已挂载到其他路径的卡，也不覆盖其他设备的挂载或强制将只读卡改为可写。非 vfat 文件系统需自行正确挂载到 `/mnt/sd`。挂载失败、未插卡、只读或回收后空间仍不足时，初始任务保持 `waiting_for_storage`，不会向未挂载的目录写照片或视频。

拔卡后模块使旧存储代次失效；自动采集若仍在使用卡，会中止并关闭文件，然后释放存储引用。模块等待旧任务释放引用，再正常卸载失效挂载，重新插卡后自动挂载；不执行强制或 lazy 卸载。若其他进程的打开文件或当前目录占用挂载点，状态为 `unmount_failed`，释放占用后自动重试。已成功完成的拍录不会因为重新插卡再次执行；拔卡中断的任务不会自动补录，仍保持每次相机启动只执行一次的规则。手动 SIGUSR1 是原有异步调试接口，不属于自动任务的存储引用管理，使用前必须确认存储 `ready=1`，且不要在拍照期间拔卡。

查看独立存储状态（不等于本次拍录任务状态）：

```sh
cat /run/ipcamera-storage/status.ini
grep '\[storage\]' /run/bf01-preview/service.log | tail -20
```

`state=ready`、`ready=1` 表示当前卡已挂载、可写且剩余空间达到阈值。其他状态包括 `no_card`（无卡）、`removing`（等旧任务释放）、`unmount_failed`（卸载失败/占用）、`mount_failed`（挂载失败）、`read_only`（只读）、`full`（空间不足）、`io_error`（I/O 错误）、`mounted_elsewhere`（卡被挂在其他路径）、`mount_conflict`（挂载点属于其他设备）和 `stopped`（监控已停止）。状态还包含设备路径、存储代次 `generation`、活动引用数及总容量、剩余容量；容量单位为字节，非 ready 状态不能仅凭旧容量数值判断卡可用。每次进入可用状态前检查临时文件创建、写入及同步；不会每 500 毫秒向 SD 卡写测试文件，运行状态只写 `/run`。

热拔插恢复不等于安全拔卡，不能保证在写入过程中拔卡后文件完整。正常取卡仍应先停止整个相机，等待退出后执行 `sync` 和 `umount /mnt/sd`；不要在监控仍运行时单独 `umount`，否则模块会重新挂载。

源照片和 MP4 按 DC100/DC309 的规则保存到 `DCIM`，使用 `DSCF` 加五位递增编号；不生成缩略图：

```text
/mnt/sd/DCIM/PHOTO/DSCF00001.jpg
/mnt/sd/DCIM/MOVIE/DSCF00001.mp4
/mnt/sd/.capture/task_XXXXXX/task.ini
```

照片和录像分别在各自目录中从已有最大编号继续递增，遗留 `.part` 也会占用编号，避免重用失败任务的路径。不依赖系统日期时间，超过 99999 后继续使用六位编号；照片和录像通过 `task.ini` 中的实际路径关联，不要求编号相同。新任务目录只保存状态清单，不存放媒体副本；项目只保存源照片和源 MP4，不提取缩略图。

任务目录仍保存在 SD 卡，改为 `.capture`，并参考 DC100 的 `custom.c` 设置 FAT `ATTR_HIDDEN | ATTR_SYS`（隐藏＋系统）属性，再同步到卡中。点目录用于 Unix 类系统的默认隐藏，FAT 属性用于 Windows；这不是访问控制，`ls -a` 或关闭系统文件隐藏等操作仍可查看，不能保证所有系统在所有设置下都不可见。非 FAT 文件系统或属性设置失败时输出警告，保留点目录并继续拍录，不为隐藏功能中断采集。

首次运行会将已有 `/mnt/sd/capture` 整体迁入 `/mnt/sd/.capture/legacy_capture`，重名则使用 `legacy_capture_001` 等空闲名称；不覆盖已有目录、不删除文件，也不移动 `DCIM` 中的媒体。旧目录内若有历史照片或录像，会随目录迁移；历史清单文本保持原样，里面的旧绝对路径可能不再有效，当前没有历史任务自动恢复逻辑。需要找旧文件时按迁移后的实际路径查找，不要继续使用旧清单中的路径。

查看本次任务与启动日志：

```sh
cat /run/ipcamera-capture/status.ini
tail -80 /run/bf01-preview/service.log
ls -lh /mnt/sd/.capture/task_*/
ls -lh /mnt/sd/DCIM/PHOTO/ /mnt/sd/DCIM/MOVIE/
```

正常结束时 `state=awaiting_ai`、`error=0`、`ai_state=pending`、`upload_decision=pending`。`task.ini` 保存在 SD 卡，运行状态文件在 `/run`，重启后更新。拍照失败、码流异常或磁盘写入失败标记 `failed`；正常停止应用时未完成任务标记 `interrupted`。录制中的临时文件是目标 MP4 后缀 `.part`（例如 `DSCF00001.mp4.part`），成功写入 MP4 尾部后才更名为最终文件；断电留下的 `.part` 不保证可播放，也不会自动恢复。不要在录制中拔卡或断电；未加入自动覆盖或循环删旧文件策略，请及时导出文件。

状态中的 `directory` 只指向本次应用启动的任务；之前的任务目录不会继续录制或自动补录。旧目录中的 `task.ini` 或 `DCIM` 中的 `.part` 文件不是“还在等录像结束”，需结合该次启动日志排查异常拔卡、掉电或写盘失败，不能通过继续等待修复。

运行状态在录像期间每约 1 秒视频时间刷新一次 `recorded_ms` 和 `video_bytes`；进度只写 `/run`，不每秒同步 SD 卡。`task_started_uptime_ms`、`storage_ready_uptime_ms`、`photo_ready_uptime_ms`、`recording_started_uptime_ms`、`completed_uptime_ms` 为开机后的单调时钟毫秒数；`photo_elapsed_ms` 为本次拍照、保存耗时，`elapsed_ms` 为任务耗时。日志立即输出状态和进度，不等待标准输出缓冲区填满。10 秒录像必须采集完整的 10 秒视频时间；这里优化的是启动、等待和写盘开销，不通过缩短片段、降低分辨率、帧率、码率或 JPEG 质量来加速。

应用在临时文件写入后同步数据，重命名后再次同步目标文件及父目录，并同步新建目录的上级目录，再发布完成状态。这一点对 FAT/vfat 尤其重要：只在重命名前同步文件、重命名后仅同步父目录，不能完整覆盖重命名造成的文件 inode 元数据更新。此修复不恢复已经变为 0 字节的旧文件，也不替代安全卸载；SD 卡自身不可靠、拔卡或掉电仍可能造成损坏。

JPEG 保存前检查 SOI/EOI 起止标记，不完整时最多重新取新帧拍摄一次，仍失败则停止本次任务并标记 `failed`，不将坏照片提交为待识别任务；这不是完整 JPEG 解码检查。实测发现同一轮上电内反复停止、重启应用可能拿到缺少 EOI 的 JPEG：上电首次任务原图可解码，部分热重启后的照片不可完整解码。当前已拦截该异常，底层原因尚未确认，不要把“文件非零”当成画质通过；完整冷启动与热重启都需分别验收，本次没有为此修改 SDK。

取卡前先确认任务完成，再执行：

```sh
/mnt/data/bf01-preview stop
cd /
sync
umount /mnt/sd && echo 'SD card unmounted; safe to remove'
```

若卸载失败，不要直接拔卡或强制卸载。原日志已有 FAT 异常时，先备份现有文件，再离线检查文件系统，不要直接格式化。

### 设置录像时长与通道

板端执行以下命令只保存配置，不启动第二个相机、不打断当前任务：

```sh
/mnt/data/ipcamera --capture-config 5 0
```

参数依次为秒数（1–300）和通道（0–2）；例如 `--capture-config 10 1` 表示下次录制 10 秒 720P。配置保存在已挂载且可写的 `/mnt/cfg/ipcamera/capture.ini`，优先于程序同目录的工厂配置。重启板子或正常停止后重新启动应用，才应用新设置；不需要重新烧录。等待当前任务结束后再重启应用，避免中断正在录制的文件。

工厂默认值位于应用源码 `resource/preview/capture.ini`，通过正常 `make ipcamera install` 随包安装：

```ini
[capture]
enabled=1
duration_seconds=10
channel=0
```

要临时关闭自动拍录，可在持久化配置中设置 `enabled=0` 并重启应用，预览与手动拍照仍可使用。再次运行 `--capture-config` 会保存 `enabled=1`。应用配置 API 为 `app_ipcam_Capture_Configure()`，当前与命令行入口一样，只对下一次启动生效。

## 单应用启动

烧录本次重新编译、安装和打包的固件后，应用已由 `auto.sh` 自动启动，不要重复执行二进制。如果需要手动切到热点模式，先等待自动采集完成，再执行：

```sh
/mnt/data/bf01-preview stop
BF01_WIFI_MODE=ap /mnt/data/ipcamera &
```

未指定 `BF01_WIFI_MODE` 时，手动执行二进制仍默认 AP；开机脚本默认 `off`。无已保存 AP 配置时，使用应用随包安装的 `ap.conf`：SSID `BF01-PREVIEW`，密码 `12345678`，信道 6。这是联调默认密码，量产前务必修改 `resource/preview/ap.conf` 并重新打包，或用原有 `bf01-preview configure-ap` 保存私有配置；`/mnt/cfg/bf01-preview/ap.conf` 优先于随包默认值。程序需要同目录的 `bf01-preview`（内部网络辅助脚本）、`bf01_atbm_ap`、`capture.ini` 和参数文件，不能只拷贝一个 ELF 文件。

手机或电脑连接该热点，在支持 RTSP/TCP 的播放器打开 `rtsp://192.168.43.1:8554/live1`；实际地址以 `ifconfig wlan0` 为准。只有收到有效 H.264 参数和关键帧后才生成 `/run/bf01-preview/media.ready` 和 `service.ready`，`pidof ipcamera` 应只有一个 PID。

其它启动方式仍只运行同一个应用，不要同时执行：

```sh
BF01_WIFI_MODE=sta /mnt/data/ipcamera &
BF01_WIFI_MODE=off /mnt/data/ipcamera &
```

`sta` 使用 SDK 已保存的网络连接；首次先用 `wifi connect` 配网。`off` 不接管 Wi-Fi，但仍运行相机并尝试开启预览服务，适用于已有网络或仅验证媒体功能。联网辅助进程异步启动，不阻塞本地拍录；辅助进程失败也不再让相机退出。停止统一应用使用 `kill -TERM "$(cat /run/bf01-preview/ipcamera.pid)"`，等待进程退出后再重启。

兼容保留 `bf01-preview start ap|sta`、`stop`、`status` 等旧命令：`start` 现在直接启动同一个 `ipcamera`，不再运行第二个相机主管进程。已启动且网络模式相同的情况下会提示已运行，不重复启动。若旧版本程序还在运行，应先正常停止旧程序，再部署新程序，不能混用新旧脚本和二进制。

## 编译

在 SDK 根目录打开同一个 Bash 终端，先加载板级环境，再编译 IPCamera：

```bash
cd /home/mayi/SDK_CV181X_BF01
export SCENES=1
source build/envsetup_soc.sh
defconfig cv1815ja_bf01_spinand
cd ipcamera_bf01
make cv1815ja_bf01_defconfig
make ipcamera
make ipcamera install
```

构建产物位于 `ipcamera_bf01/install/`，包含 `ipcamera`、BF01 参数、ATBM AP 控制工具和运行脚本。环境初始化、配置、编译和安装要在同一个终端完成。

## 合入固件

和 DC100/DC309 一样，先安装 IPCamera，再将安装目录打进 SDK 的 data 分区，最后打 rootfs 和升级包。以下命令在同一个 Bash 终端执行：

```bash
cd /home/mayi/SDK_CV181X_BF01
source build/envsetup_soc.sh
defconfig cv1815ja_bf01_spinand
cd ipcamera_bf01
make install
make pack_data
cd ..
pack_rootfs
pack_upgrade
```

`make pack_data` 会把 `ipcamera_bf01/install/` 安装到 `install/soc_cv1815ja_bf01_spinand/data/` 并调用 SDK 的 `pack_data`；板端由现有 `S99user` 执行 `/mnt/data/auto.sh`，无需手工修改生成后的 rootfs。若使用 `build_cvitek.sh pack_data`，脚本会在更新 data 分区后自动重新生成 `upgrade.zip`，避免升级包继续使用旧的 `data.spinand`。

默认上电启动相机完成拍照和 MP4 录像，网络辅助模式为 `off`，随包包含上述联调用 AP 配置。确认手机连接和预览正常后，可保存 `ap` 或 `sta` 开机网络模式；相机自动采集不依赖网络连接。本次只改应用；如果此前已验证 4M JPEG pipeline，不需要为本次 MP4 流程重编 RTOS。

## 板端使用

预览使用 ATBM 固件提供的 AP 模式；没有使用 `hostapd` 或独立 DHCP 服务。以下为兼容的管理命令；data 分区部署时将 `/usr/bin/bf01-preview` 换成 `/mnt/data/bf01-preview`。如需修改热点（SSID、WPA2 密码、信道）：

```sh
/usr/bin/bf01-preview configure-ap BF01-PREVIEW '替换成至少8位密码' 6
/usr/bin/bf01-preview stop
/usr/bin/bf01-preview start ap
/usr/bin/bf01-preview status
```

信道参数支持 1–13；请按设备部署地区及环境选择允许使用的信道。板端保存的凭据位于 `/mnt/cfg/bf01-preview/`，权限为仅 root 可读写，覆盖镜像内的工厂配置。工厂配置以 `0600` 权限打包；不要公开分发含私有密码的镜像。管理脚本或开机启动时日志在 `/run/bf01-preview/service.log`，直接执行二进制时日志默认输出到终端。启动 AP 和预览就绪状态可通过 `status`、`/run/bf01-preview/ap.ready` 和 `/run/bf01-preview/media.ready` 检查。

手机连接热点后，可用支持 RTSP/TCP 的播放器测试：

```text
rtsp://<板端 wlan0 地址>:8554/live1
```

JL25 客户端控制服务使用 TCP 80，设备状态长连接使用 TCP 6035，事件连接使用 TCP 8222；设备发现使用 UDP 49142。预览接口只响应视频预览相关请求，不支持其它相机功能。停止预览：

```sh
/usr/bin/bf01-preview stop
```

停止会请求 ATBM 固件切回 STA，并尝试恢复 SDK Wi-Fi 服务。若需要开机自动进入 AP，先完成一次 AP 配置，再执行：

```sh
/usr/bin/bf01-preview autostart ap
```

该设置写入持久化的 `/mnt/cfg`，下一次上电生效；恢复默认不接管 Wi-Fi（本地自动拍录仍启动）：

```sh
/usr/bin/bf01-preview autostart off
```

不建议把 `--boot ap` 用于首次启动且未随镜像提供 AP 配置的场景。默认保持 `off`，确认板端实际 AP/手机连接工作正常后再选择网络模式。`bf01-preview boot` 是旧兼容入口，`off` 时不会启动应用；正常固件启动由 `auto.sh` 完成本地采集，不使用这个旧入口。

## 4M 单张 JPEG 拍照

当前 GC4683 的 4M 模式输出为 2560×1440（368.64 万像素）。照片保留当前 ISP/HDR 处理后的完整输出尺寸，不裁剪、不缩放；输出为有损 JPEG，不是 Sensor RAW，也不从 H.264 预览流截图。

RTOS pipeline 保留原有 VPSS GRP0 / VENC0–2 三路视频，新增 VPSS GRP1（Device0）CHN0，使用独立 VB Pool4（三块全尺寸 NV21 缓存、取帧深度 1），与原有 GRP0 共同接收 VI0。VENC3 为 2560×1440 JPEG，质量 85，码流缓存 4 MiB，关闭 ES buffer queue，采用不绑定、手动送帧的方式。应用收到请求时先丢弃队列内旧帧，再取新帧编码、保存并释放资源。

此变更必须同时更新 RTOS 和应用；只替换 `param_config.ini` 或只执行 `pack_rootfs` 不会创建 RTOS 的拍照通道。在已同步 BF01 BSP 的 SDK 根目录，同一个终端依次执行：

```bash
export SCENES=1
source build/envsetup_soc.sh
defconfig cv1815ja_bf01_spinand
build_alios
cd ipcamera_bf01
make ipcamera && make ipcamera install && make ipcamera pack_data
cd ..
pack_rootfs && pack_upgrade
```

每步成功后再执行下一步，烧录更新后的完整升级包。应用必须使用本次打包的参数文件。正常日志应包含 `Use fastboot venc[3]: codec=26, size=2560x1440`（PT_JPEG），原有三个 RTSP session 仍只使用 VENC0–2。

板端先启动预览或应用，确认 SD 卡已挂载到 `/mnt/sd` 且可写，再触发拍照：

```sh
mount | grep ' /mnt/sd '
kill -USR1 "$(pidof ipcamera)"
sleep 2
ls -lh /mnt/sd/Venc3_idx_*.jpg
```

一次手动触发保存一张照片，文件名仍沿用应用的 `Venc3_idx_0.jpg`、`Venc3_idx_1.jpg` 格式；自动任务照片使用 `DCIM/PHOTO/DSCF%05d.jpg`。不要高频连续发送信号，标准信号和单次待处理标志可能合并请求。程序重启或计数达到 1000 后会重用手动拍照编号，应及时转存照片。手动触发前仍需确认 SD 卡已挂载到 `/mnt/sd`；自动流程会尝试挂载卡，但手动接口本身不负责挂载。自动拍照与手动拍照共用 JPEG 编码互斥锁，避免同时送帧。

本次不增加 APP/HTTP 拍照接口。验收时需检查实际 JPG 尺寸为 2560×1440、画面完整、重复拍照正常，并在拍照和 MP4 录像过程中持续观察原有预览是否正常。旧 `/tmp/rec` 调试入口仍是裸流测试，不属于本次 MP4 流程，不要用它验证 MP4。

## MP4 录像收音

BF01 默认启用 `CONFIG_MODULE_MEDIA_AUDIO=y`。下文为早期 MIC-only 录像版本的说明。本地 RTSP 仍保持视频预览；当前云端推流使用 PCMA，见上文“云端直播音频”。

BF01 即使使用旧 `param_config.ini`（缺少 `capture_only`，或保留 8 kHz / G726 配置），也会在内存中固定为 16 kHz / 16 bit / 单声道、内置 ADC、每帧 1024 点，关闭旧 VQE/对讲配置，不会改写板端参数文件。ADC 音量沿用合法的 `adclvol`（0–24）；越界回退为 9，0 表示静音。源参数文件仍设置 `capture_only=1` 便于查看，但 BF01 的禁用播放策略不依赖新 INI。因此 `make ipcamera` 后使用 `sm3_zh_bf01 -s` 仅推送程序并重启，也会启用 MIC-only 录像，不再落入旧完整音频链路；无需为本修复改 SDK/BSP 或重新烧录整包。应用接管之前的启动阶段由 SDK/RTOS 控制，不属于此应用静音覆盖范围。

录像链路为：MIC → 16 kHz / 16 bit / 单声道 PCM → 有界采音队列 → FFmpeg AAC-LC（48 kbps）→ 与选定通道的 H.264 交错封装为 MP4。沿用原来先拍照再录像的流程、录像时长配置和文件路径，不保存独立 PCM 或 AAC 文件。视频不重新编码；三路分辨率选择共用一个 MIC。音视频以录像首个关键帧建立时钟映射，音频按采样数连续计时，录像结束后排空编码器再发布最终文件。

修改音频编译开关后，构建规则会使应用及模块对象根据 `.config` 重新编译，避免旧对象仍使用关闭音频时的结构或条件编译结果。按既有流程执行 `make ipcamera`、`make ipcamera install`、`make ipcamera pack_data`，再打包 SDK 固件即可。现有板端驱动若已正常注册采集设备，本功能不要求更改 SDK/BSP。

板端正常启动应出现 `[audio] MIC ready`，录像时出现 `[audio] video/PCM clock mapping` 和 `[audio] MP4 AAC started`。最终任务应为 `state=awaiting_ai`、`error=0`。在电脑拉取实际 MP4 后检查：

```sh
ffprobe -v error -show_entries stream=codec_name,codec_type,sample_rate,channels,start_time,duration -of json DSCF00001.mp4
ffmpeg -v error -i DSCF00001.mp4 -f null -
```

应包含 H.264 视频轨和 AAC、16000 Hz、单声道音轨。还需实际播放并在拍摄时拍手或说话，检查声音内容和口型/拍手同步，不能只凭存在音轨判定音质和同步合格。

MIC 初始化失败时保留预览和拍照能力，但自动录像会报告失败，不把无声录像标记为有声任务成功。采音队列溢出、音频数据不连续、SD 拔出、取消或尾部采音超时也会失败退出；不会通过无限等待、补一整条静音或录像后转码掩盖问题。未完成文件不作为最终 MP4 发布。

2026-10-27 正式修改版冷启动实测：1080P / 通道 0 / 10 秒任务 `task_DbLBXl` 和 720P / 通道 1 / 5 秒任务 `task_V3TjaZ` 都完成真实拍照、录像并进入 `awaiting_ai`，错误码为 0。拉取文件后确认分别为 150/75 帧 H.264，加 16 kHz 单声道 AAC，音视频均可完整解码且音频不是全零。从任务线程启动到文件发布分别约 11.017 秒、5.854 秒，不是整机上电总耗时。板端视频时钟与 Linux 采音时钟约有 3.74–3.76 秒偏移，已通过首帧映射处理。

当前板端 FFmpeg 版本生成的文件，两条轨道的时长分别为 10.000/5.000 秒，容器总时长可能显示 10.064/5.064 秒，含一个 AAC 帧级的编码时延/填充；这不表示录制未结束。实际人声响度和拍手/口型同步仍需现场试听确认，通道 2 的冷启动及无线观流同时录像也需要后续验收。测试未修改原有 JPEG 热重启处理；原版应用也曾在反复热重启时出现不完整 JPEG，应与本次冷启动验证区分。

## 小核上电三连拍（2026-10-28）

此模式替代前文的 Linux 单张上电拍照及自动 AP/STA 启动流程。BF01 小核在
`MEDIA_VIDEO_Init` 成功后自动抓取三张 1920×1440 JPEG，相邻照片目标间隔
500 ms，并检查帧 PTS，避免把同一帧重复编码。2560×1440 传感器画面居中
裁剪为 1920×1440，不拉伸。首张仍需等待小核媒体初始化及有效帧，尚未承诺
从外部触发/上电到首张在 500 ms 内完成，需实机测量。

启动时不运行 Wi-Fi boot 服务，应用也强制网络模式为 off，不加载 Wi-Fi 驱动、
不启动热点或联网；旧 AP/STA 配置不会使本模式自动开启 Wi-Fi。驱动源码和编译
选项默认关闭，保留驱动源码；当前生成的 `build/.config` 也已关闭
`CONFIG_ATBM6461_BF01` 和 `CONFIG_CP_EXT_WIRELESS`。旧产物可能仍含驱动文件，
但不会自动加载。本次不是硬件断电，后续 Wi-Fi 负责人可以重新启用。

数据交接顺序：

1. 小核 JPEG 存入多媒体保留内存，每张最多 2 MiB，三张总共最多 6 MiB；
   不等待 Linux、SD 挂载或网络，也不会持续循环拍照累积内存。
2. Linux `ipcamera` 通过独立 IPC 端口接收并校验大小/CRC/JPEG 头尾，暂存
   `/run/ipcamera-burst/photo0.jpg`～`photo2.jpg`，该目录必须位于 tmpfs。
3. SD 尚未就绪时状态为 `waiting_for_storage`；SD 就绪后使用原有命名规则保存
   `/mnt/sd/DCIM/PHOTO/DSCFxxxxx.jpg`，每张经 `.part`、fsync、rename 发布。
4. 三张照片及任务记录落盘成功后才通知小核释放缓存，并删除 `/run` 临时照片。
   小核或接收失败会报错，不偷偷改回 Linux 重新拍三张。内存暂存不抗断电。
5. 保留原来自动录像和 AI 待处理流程；本次没有改成 H.265/60 fps，三路预览
   编码也未改动。任务记录的 `photo` 为第一张，`photo1/2/3` 为三张照片路径。

必须同时更新小核和应用。已加载 SDK BF01 环境的终端先执行 `build_alios`，
该命令更新 SDK 输出中的 yoc 镜像；然后在应用目录执行 `make ipcamera`、
`make ipcamera install`、`make ipcamera pack_data`，最后回 SDK 执行
`pack_rootfs`、`pack_upgrade`。烧录包必须包含新 yoc，不能仅推送应用 ELF。

烧录后检查：

```sh
cat /run/ipcamera-capture/status.ini
ls -lh /run/ipcamera-burst/
ls -lh /mnt/sd/DCIM/PHOTO/
grep 'boot-capture' /run/bf01-preview/service.log
```

小核日志含 `[boot-capture] photo=... captured_ms=... pts=...`；状态记录还包含
`photo1_rtos_ms` / `photo1_pts_us` 等三张时间戳。小核时间与 Linux 时间不能
直接相减推算上电耗时。完整保存后 `/run/ipcamera-burst/` 应为空。
冷启动时不插 SD，可先确认三张已经缓存，再插卡检查自动落盘及文件完整性。
小核连拍未完成时拒绝手动 SIGUSR1 拍照，避免双核争用 JPEG 通道。

本次应用和小核已交叉编译；主机模拟验证三连拍调度、帧 PTS 去重、分包传输、
丢回复重试、CRC、取消、SD 缺失和同步失败时保留源缓存，ASan/UBSan 检查通过。
这些不等于硬件验收。2026-10-28 上板发现小核抓拍线程默认 4 KiB 栈不足，
在获取 VPSS 帧时发生栈溢出，尚未完成三连拍。本次仅为抓拍线程显式分配
32 KiB 栈，在线程创建时设置 detached 并检查属性/创建错误；没有增加全局线程
默认栈，也没有修改 SD 保存逻辑。新 yoc 需重新编译烧录，再验证照片和时间戳。
同时按原厂 JPEG 示例补齐 `u16InitialDelay = CVI_INITIAL_DELAY_DEFAULT`，修复
日志中的 `s32InitialDelay = 0` / `CVI_VENC_SetRcParam` 错误，避免 JPEG 通道初始化
提前退出，导致栈问题修复后仍无法编码。
启动日志应包含 `[boot-capture] worker started: stack_bytes=32768`，随后出现
三条 photo 日志及 `burst finished: count=3 error=0`，才代表三连拍完成。

## 验证边界

自动采集流程已进行主机模拟测试：三种分辨率各 5 秒/10 秒 MP4 均检查时长并完整解码；验证先拍照后录像、任务目录唯一、无卡等待、配置非法、拍照失败、码流异常及正常退出中断的状态。交叉编译和链接使用项目已有的 FFmpeg 静态库，不新增板端 FFmpeg 共享库依赖。这些测试不等于板端通过，仍需烧录后验证 SD 自动挂载、真实硬件时间戳、MP4 可播放、采集同时预览以及 5 秒/10 秒设置生效。

已在本机回环接口用当前预览服务源码验证 HTTP 响应：视频未就绪时 `/SetMode?VideoCapture` 拒绝请求，就绪时返回 `VideoCapture`；`/Misc?Info`、`/app/getmediainfo` 和 TCP 6035 首次心跳也通过。该回环测试不经过 ATBM 无线链路、AP 固件或手机 APP，不能证明 AP 地址分配/DHCP、APP 握手兼容性或实际 H.264 解码；这些还需要在板端和手机上验证。

2026-10-26 临时程序实机验证：任务 `task_caActe` 的 1080P MP4 为 150 帧、10.000 秒，可完整解码；正常卸载、重挂后照片/视频校验值和任务记录一致。该轮照片保存耗时 95 ms，从采集线程启动到 MP4 完成同步为 10666 ms；这不是整机上电总耗时，也不代表该轮 JPEG 质量通过（该轮热重启照片缺 EOI）。新增完整性检查后已在板端正确拒绝不完整 JPEG，旧正式 ELF 未替换；修复后完整冷启动拍录还需重新编译烧录验证。
