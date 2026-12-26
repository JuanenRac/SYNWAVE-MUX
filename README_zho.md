<!-- =============================================================================
SYNWAVE-MUX
Copyright (C) JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
GPL-3.0-or-later - see LICENSE
============================================================================= -->

<p align="center">
  <img src="images/SYNWAVE_BANNER.svg" alt="SYNWAVE-MUX banner" width="100%">
</p>

# SYNWAVE-MUX

<p align="center">
  <a href="README.md">English</a> |
  <a href="README_spa.md">Español</a> |
  <a href="README_deu.md">Deutsch</a> |
  <a href="README_fra.md">Français</a> |
  <a href="README_ita.md">Italiano</a> |
  <a href="README_jpn.md">日本語</a> |
  <b>简体中文</b> |
  <a href="README_por.md">Português</a>
</p>

**按广播标准进行复用，面向 FM 和 DAB。**

<p align="center">
  <img src="https://img.shields.io/badge/License-GPL%203.0--or--later-D90429.svg" alt="GPL-3.0-or-later">
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-5E656E.svg" alt="Language: C++20">
  <img src="https://img.shields.io/badge/Version-0.1.2-D90429.svg" alt="Version: 0.1.2">
  <img src="https://img.shields.io/badge/Maturity-scaffolding-0B0B0D.svg" alt="Maturity: scaffolding">
</p>

---

**真实状态:** 本仓库处于初期阶段。仅实现了下列内容，也未在任何 SYNWAVE 实体硬件上运行过。

---

## 📋 概览

| | |
|---|---|
| 版本 | `0.1.2` |
| 成熟度 | 初期阶段 |
| 技术栈 | C++20 |
| 目标环境 | 计算模块上的 Linux |
| 许可证 | GPL-3.0-or-later |
| 测试 | 38 (`ctest`) |

## 📡 项目简介

按广播标准进行复用，面向 FM 和 DAB。

SYNWAVE 是一个数字 FM（87-108 MHz）与 DAB（174-230 MHz）发射机/激励器项目，提供用于外部功放的低电平射频输出。以上为设计目标，并非实测数据。

## 🧩 架构

<p align="center">
  <img src="images/architecture.svg" alt="架构" width="100%">
</p>

它接收来自 SYNWAVE-ENCODER 的帧。FM 复合信号和 RDS 数据由 SYNWAVE-MUX 生成；DAB 的 OFDM 将在 FPGA 中生成，而不在计算模块上。

### 第一个实验室阶段的范围

仅 FM、单载波、无功率放大器。SYNWAVE-MUX 构建 FM 复合信号（MPX）和 RDS 数据；SYNWAVE-ENCODER 只负责准备音频和业务信令。一切都在主机上用合成信号运行；尚未在 SYNWAVE 硬件上运行过任何内容。

### 复合信号模型

`MpxEncoder` 每处理一对左/右采样就生成一个复合信号采样：单声道和信号、38 kHz 差信号、19 kHz 导频（约 9 %）以及 57 kHz 的 RDS（导频的三倍，因此与导频锁定）。复合信号采样值 1.0 代表基准频偏（最大 75 kHz）。`rds.hpp` 包含 RDS 分组编码、组调度器和测试所用的解码器。所有设置都来自配置文本，见 `docs/examples/mux.conf`。

### FM 信号引擎

`synwave-signal-fm` 将 WAV 文件转换为每块 5 ms 的 FM 复合信号：跟随信号源时钟的异步重采样器、预加重、15 kHz 限带、导频和 RDS。数据块经共享内存区送到使用虚拟时钟的**模拟** FPGA，最后写入标明为模拟数据的文件。可以把 SYNWAVE-ENCODER 的多频段处理器接入该路径（`audio_processor`，默认关闭）。不进行任何发射；见 `docs/RUNNING.md`。

### EDI 输入

`include/synwave/edi.hpp` 是 DAB+ 复用集的模型，该复用集以 EDI 形式从外部编码器或复用器到达，使 SYNWAVE 能够发射和监测音频在别处编码的复用集。读取器非常严格：与设置所允许的内容不完全一致的帧会被拒绝，并给出具名原因（`Error`），不做任何修复。

- AF 层：`AF` 同步字、负载长度、序列号、版本字节（CRC 标志、主版本、次版本）和负载类型 `T`（TAG 包），其后是对之前所有内容计算的 CRC-16（多项式 0x1021，初始值 0xFFFF，结果取反）。长度必须与收到的字节数完全一致；只要 `require_crc` 开启，缺少 CRC 的帧就会被拒绝。
- TAG 项：四个字符的名称、以位为单位的长度（整数个字节）和值。第一项必须是协议项 `*ptr`（`DETI`），最多允许一个 `deti` 项，子信道项 `est<n>`（n 从 1 到 `max_sub_channels`）不得重复，允许 `*dmy` 填充，其他任何名称都会被拒绝，除非开启 `allow_unknown_tags`。对负载大小和项数的限制可防止帧无限增长。
- `StreamReader` 还会检查序列号是否按模 65536 依次递增（`strict_sequence`）；每出现一次跳号就拒绝一次。
- `include/synwave/edi_synth.hpp` 生成合成帧（由少量参数生成的有效帧，以及按所选方式破坏它们的构件），并提供带种子的随机生成器用于模糊式测试。
- 所有限制都来自配置文本，见 `docs/examples/edi.conf`。

DETI 项遵循 ETSI TS 102 693（图 6）：标志和帧计数（FCTH 模 20，FCT 模 250）、STAT、MID、FP、MNSC，随后是可选的时间戳（8 字节）、FIC（96 字节，按 MID 指示在模式 III 下为 128 字节）和 RFUD（3 字节）。可选项 `info`、`nasc` 和 `frpd` 会被接受但不使用。以上内容尚未接触过真实的 EDI 源，也未在 SYNWAVE 硬件上运行过。不涉及音频编解码器：音频到达时已经编码。

### 快速信息信道（FIC）

`include/synwave/fic.hpp` 根据子信道和业务列表生成传输模式 I 至 IV 的 DAB 复用集的 FIC（ETSI EN 300 401）：每个 FIB 含 30 字节 FIG 和一个 CRC，每 24 ms 三个 FIB。`Carousel::next` 给出下一个 CIF 的 96 字节：每四个中有一个以 FIG 0/0 开头，每 96 ms 发送完整的 FIG 0/1 和 FIG 0/2，标签（FIG 1/0 和 FIG 1/1）放在剩余空间里，每个至少每秒一次。支持流模式音频（等差错保护 A 组和 B 组，DAB 音频还可用不等差错保护，见 `include/synwave/uep.hpp`，表 8 和表 15）和 16 位业务标识符。也能发送带 32 位业务标识符的分组组件、业务链接、频率信息和扩展标签（FIG 2）的信令（`docs/SIGNALLING.md`）；分组数据本身不在这里生成。日期时间、国家、语言、节目类型、插播和幻灯片信令为可选项（见 `docs/RUNNING.md`）。它只在主机上生成字节。

### 复用与 ETI、EDI 输出

`include/synwave/multiplex.hpp` 将 FIC 与主业务信道合并：`Multiplexer::next` 每 24 ms 给出一个逻辑帧，包含 96 字节的 FIC，以及每个子信道已送入数据（DAB+ 时为编码器的超帧）中接下来的“比特率 × 3”字节。凑不满一帧的子信道发送零并记一次欠载；其队列有上限。`write_eti_ni` 将该帧写为 ETI(NI)（ETSI ETS 300 799）：同步字、帧特征、码流特征、帧头 CRC、主码流及其 CRC，填充到 6144 字节，帧带有时间时附带时间戳。`read_eti_ni` 检查以上全部内容，供测试使用。

`include/synwave/edi_out.hpp` 将同一帧写为 AF 包，含一个 DETI 项和每个码流一个 `est<n>` 项（ETSI TS 102 693），EDI 输入读取器可接受。四种传输模式均可写出；时间戳尚未在单频网中试过。

### PFT 层与 UDP

`include/synwave/pft.hpp` 将 AF 包切分为 PFT 分片（ETSI TS 102 821 第 7 条），带帧头 CRC 和可选的传输地址，并可在有限内存内按任意顺序重组。启用 FEC 时，包以 Reed-Solomon RS(255,207)（`rs.hpp`，可处理错误和删除）保护并在分片间交织，因此每个包最多可丢失 5 个分片，或有部分字节出错。只有当 AF 长度和 CRC 正确时才交付包。

`include/synwave/udp.hpp` 通过 IPv4 UDP 发送数据报。**发送默认关闭**（`udp_enabled`）；设置见 `docs/examples/edi_out.conf`。仅在环回地址上试过：尚未与其他 EDI 设备交换过任何数据。

### 网络输入与输出

`synwave-muxd` 从像 ODR-AudioEnc 那样通过 **ZeroMQ** 发布的编码器（DAB+ 和 DAB）接收子信道，或通过 TCP、UDP 接收 EDI。同一路 EDI 还可以发往最多 **16 个附加目的地**（带独立 PFT 与 Reed-Solomon 保护的 UDP，或 TCP），每个都有单独的开关。启用 `watch_multiplex` 后，标签和业务信息的改动会**不停机**生效；复用结构的改动会被拒绝。链路服务通过同一个应用文件接收这些设置和复用配置，先试运行，运行不起来就退回。出厂时全部关闭；这些输入没有身份验证和加密。

### 串流电台

`synwave_stations.py` 把网络电台串流组成一个 DAB+ 复用集，以 ETI 和 EDI 输出，由 ODR-AudioEnc 或自定义命令编码。每个电台可选择声道模式（DAB+：立体声、单声道或参数立体声；DAB：立体声、联合立体声、双单声道或单声道），或由外部编码器供给。参数立体声只有在选择后才使用。这是运行在计算机上的软件：不发射任何信号，也未用接收机试过。见 `docs/STATIONS.md`。

## 🔧 当前内容

用 C++ 实现并经主机测试：计划频率与 FM、DAB 目标频段的核对、FM 复合信号模型和基础 RDS 生成器、EDI 输入读取器、DAB FIC 生成器、带 ETI 和 EDI 输出的复用器、PFT 层、复用配置文本，以及信道编码和 OFDM 的参考模型。一个服务程序通过文件或网络将复用器连接到信号源，带时间戳和可选的业务信息。复用器发送分组组件、业务链接和频率信息的信令，但不生成分组数据本身。尚未与其他设备交换过任何数据。EDI 还可经两条网络路径传输并在输入端合并，带丢包统计和用于测试的故障注入；仅在主机和回环地址上试过。还仅在主机上仿真了单频网和时间基准丢失；不发射任何信号。DAB 业务还可以使用不等差错保护或等差错保护的 B 组。转发程序（`synwave-ediforward`）通过 UDP 和 TCP 将收到的 EDI 流继续发出，FM 信号引擎为模拟的 FPGA 写出复合信号数据块。所有网络输出默认关闭。链路服务还可用 SYNWAVE-ENCODER 的编码器对真实音频（文件、网络流、声卡、AES67 或 RTP）编码，并提供 Debian 安装脚本；未写入配置的音源一律不启用。不发射任何信号。

流媒体电台的响度由本项目自带的轻量响度均衡器调整（ffmpeg 的 loudnorm 仍可选用）；将 ETI 和 EDI 写入文件出厂时关闭，TCP 和 UDP 实时输出保持不变。

## 📊 项目状态

| 项目 | 状态 |
|---|---|
| 结构、测试与 CI | 🟡 |
| 功能 | 🟡 |
| 实体硬件验证 | 🔴 |

🟡 已开始，💡 计划中，🔴 未进行。

## 📂 仓库结构

```text
SYNWAVE-MUX/
├── .github/
│       # 工作流与模板
├── docs/
│       # 文档与插图来源
├── images/
│       # 横幅、图标和插图
├── include/
│       # 公共头文件
├── tests/
│       # 测试
├── tools/
│       # 仓库工具与校验器
├── README.md, README_deu.md, README_fra.md, README_ita.md
│   README_jpn.md, README_por.md, README_spa.md, README_zho.md
│       # 本文档的八种语言版本
├── CODE_OF_CONDUCT.md, CONTRIBUTING.md, SECURITY.md
│   SUPPORT.md
│       # 贡献、行为准则、安全与支持
├── .gitattributes, .gitignore
│       # Git 设置
├── CMakeLists.txt
│       # 构建配置
├── build-test.bat, build-test.sh, build.bat, build.sh
│   test.bat, test.sh
│       # 构建、测试和运行脚本
├── CHANGELOG.md
│       # 变更记录
├── LICENSE
│       # 许可证全文
└── synwave.project.json
        # 项目清单
```

<p align="center">
  <img src="images/repository-structure.svg" alt="仓库结构" width="100%">
</p>

## 🚀 快速开始

先校验仓库，再构建和测试。构建也会在 GitHub Actions 中运行。

```bash
python tools/synwave_ci_validate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

## 🛡️ 安全

默认不发射任何信号。解除保险与配置相互独立，独立的硬件射频禁止具有最终决定权；过期或缺失的数据视为未知，绝不视为正常。在大多数国家，发射需要许可证。

## 🔗 相关仓库

**SYNWAVE** 由相互独立的仓库组成。每个仓库有自己的版本、测试和 README，完整列表如下：

* **[SYNWAVE-CORE](https://github.com/JuanenRac/SYNWAVE-CORE)** - SYNWAVE 的共享模型：其他仓库所依赖的契约和定义。
* **[SYNWAVE-DOCS](https://github.com/JuanenRac/SYNWAVE-DOCS)** - SYNWAVE 的公开文档，以及绘制品牌图形并生成所有仓库 README 的工具。
* **[SYNWAVE-SERVER](https://github.com/JuanenRac/SYNWAVE-SERVER)** - SYNWAVE 的服务器：客户端获取 API、状态和编排功能的唯一入口。
* **[SYNWAVE-STUDIO](https://github.com/JuanenRac/SYNWAVE-STUDIO)** - 用于在电脑上配置和操作 SYNWAVE 的 Web 应用。
* **[SYNWAVE-HMI](https://github.com/JuanenRac/SYNWAVE-HMI)** - 设备的本地控制台，运行在 ESP32-P4 触摸屏上。
* **[SYNWAVE-ANDROID](https://github.com/JuanenRac/SYNWAVE-ANDROID)** - 用手机或平板监控和控制 SYNWAVE 的 Android 应用。
* **[SYNWAVE-IOS](https://github.com/JuanenRac/SYNWAVE-IOS)** - 用于监控和控制 SYNWAVE 的 iPhone 应用，移植自 Android 版。
* **[SYNWAVE-WATCH-ANDROID](https://github.com/JuanenRac/SYNWAVE-WATCH-ANDROID)** - 在手腕上查看警报和简要状态的 Wear OS 应用。
* **[SYNWAVE-MEDIA](https://github.com/JuanenRac/SYNWAVE-MEDIA)** - 媒体接入：编码之前的信号源、缓冲、重采样和元数据。
* **[SYNWAVE-ENCODER](https://github.com/JuanenRac/SYNWAVE-ENCODER)** - SYNWAVE 项目自主开发的编码引擎。
* **SYNWAVE-MUX** (本仓库) - 按广播标准进行复用，面向 FM 和 DAB。
* **[SYNWAVE-BROADCAST](https://github.com/JuanenRac/SYNWAVE-BROADCAST)** - 播出业务的排期与协调：配置档、连续性和故障切换。
* **[SYNWAVE-CONTROL](https://github.com/JuanenRac/SYNWAVE-CONTROL)** - 服务与硬件之间的边界：抽象层、驱动和监督。
* **[SYNWAVE-FPGA](https://github.com/JuanenRac/SYNWAVE-FPGA)** - FPGA 设计：信号通路的实时部分及其硬件保护。
* **[SYNWAVE-RF](https://github.com/JuanenRac/SYNWAVE-RF)** - 射频控制：配置档、发射许可、校准数据和遥测。
* **[SYNWAVE-RF-ANALYZER](https://github.com/JuanenRac/SYNWAVE-RF-ANALYZER)** - 对从输出信号耦合出的采样进行采集和测量。
* **[SYNWAVE-HARDWARE](https://github.com/JuanenRac/SYNWAVE-HARDWARE)** - 载板设计文件：转换器、时钟、低电平射频和联锁。
* **[SYNWAVE-PA](https://github.com/JuanenRac/SYNWAVE-PA)** - FM 与 DAB 独立功放级及其滤波和散热的设计。
* **[SYNWAVE-POWER](https://github.com/JuanenRac/SYNWAVE-POWER)** - 电源、直流配电、保护和上电时序的设计。
* **[SYNWAVE-FIRMWARE](https://github.com/JuanenRac/SYNWAVE-FIRMWARE)** - 模块内控制器的固件：功放模块、电源和辅助监督器。
* **[SYNWAVE-OS](https://github.com/JuanenRac/SYNWAVE-OS)** - 计算模块的 Linux 镜像，包含服务、更新和恢复功能。
* **[SYNWAVE-INFRA](https://github.com/JuanenRac/SYNWAVE-INFRA)** - 交付：打包、签名、组件清单、部署和回滚。
* **[SYNWAVE-TOOLS](https://github.com/JuanenRac/SYNWAVE-TOOLS)** - 开发工具：校验器、诊断、日志分析和实验室辅助工具。
* **[SYNWAVE-TEST](https://github.com/JuanenRac/SYNWAVE-TEST)** - 面向整个生态系统的模拟器、一致性向量和测试台。
* **[SYNWAVE-SDK](https://github.com/JuanenRac/SYNWAVE-SDK)** - 供调用 SYNWAVE 公共 API 的程序使用的客户端库。
* **[SYNWAVE-UPDATER](https://github.com/JuanenRac/SYNWAVE-UPDATER)** - 在计算机上逐个查找、安装和更新 SYNWAVE 仓库，可使用命令行或支持八种语言的窗口。

## 👤 作者

**JuanenRac (Electro Hobby 3D)** · electrohobby3d@gmail.com

## 📄 许可证

参见 [LICENSE](LICENSE) (GPL-3.0-or-later).
