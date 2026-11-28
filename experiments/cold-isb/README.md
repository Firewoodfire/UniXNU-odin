# 21H461 · 冷启动 post-ISB 单点实验

**唯一要测的问题：XNU 首核是否执行过原有的 `MSR SCTLR_EL1,x0; ISB`，并能在当时的翻译下写出独立色块？** `cold` 指 XNU 的 `start_first_cpu` 路径（`x21 == 0`），不是对手机断电状态的断言。它不是一份日常启动镜像，也不是 `arm_init` 测试。

对照是[五色实机记录](../../docs/21h461-entry-review.md)中的 04:22 镜像 `4c9e37ec516872072efcc4649cfbd0402e48b6d25311eb6168d0277ca7d8d2ef`。默认[五块补丁](../../patches/xnu/odin-early-entry-markers.patch)和[默认清单](../../patches/xnu/series)不启用实验。色块思路来自 [chenmingjie1 的同板诊断](https://github.com/chenmingjie1/UniXNU-odin/tree/b6e4bf9c43957d8b8dcd56dba3e63e4bb34bee80/patches/xnu)；[板级、固件和内核上游致谢](../../README.md#来源与致谢)。别把上游 iOS 16.5 的运行结果算到本实验上。

## 本轮结果（2026-11-28，UTC+08:00）

| 环节 | 实际结果 |
| --- | --- |
| 主机编译 | 63 项补丁按序应用，正常编译并以 `-0x1000000` 预链接。仅入口汇编变化；`arm_init.c` 仍为 `46dabcb3fa33b61787fbadf46a8438aa9cd1109428a0294cb0c734997238feb8`。26 份缺失公开头文件由本地缓存恢复，既核对原 Git blob 又核对其归档 SHA-256。 |
| 机器码 | 链接产物 SHA-256 `2ba571231b42fba3d606c4a7fa8914cad62e30fce2111a7bc446d1cb43e7b493`。真件正例通过，**191 个负例全部被拒绝**，包括换哈希的旧五格与 `031e…`。候选的原生 `MSR SCTLR_EL1` / `ISB` 位于 `0xfffffff007416550` / `0xfffffff007416554`，`AT S1E1W` 在 `0xfffffff007416598`，青格入口在 `0xfffffff0074165ec`。板级 17 套主机测试也通过。 |
| 最终镜像 | 85,413,888 字节，SHA-256 `9dc1c23436356bad47abb975fffe6a61aa5c3258c366c0032c137d766205eb71`。最终镜像及待发送副本的 FAT 都读回上述 `2ba57123…` 内核；FAT SHA-256 `7d1928517cead06d5ba5c355d7889185386ea3d752f837f690c2d2c0e9e1589e`。对照的固件、Android DTB、ADT 和菜单保持一致。把真实旧内核换入测试副本再重算 Android ID 仍被拒绝；混淆固件和 XNU 哈希、使用过期 FAT 清单也都被拒绝。 |
| 临时启动 | **08:33:18**，已核对授权目标及产品 `odin`。仅一次 `fastboot boot`，`Sending OKAY`、`Booting OKAY`，返回码 0，总计 4.549 秒；无 `flash`，无重试。 |
| 实机执行 | **已确认第六格 `mark5`。** 操作者随后提供的面板照片中，红、洋红、蓝、橙、灰之后有独立的青色方块，其右侧恢复为绿色横条。照片附件 SHA-256：`bf56489329146b12b3e6b6451384895d8b6acc07f30de1f89381464a662500fb`。原图私存，不随仓库发布。 |

附件为 1672×2508 像素。以照片左上角为原点，取 13×13 像素的 RGB 中位数：第六格中心附近 `(877,124)` 为 `(0,182,195)`，右侧绿色横条 `(962,124)` 为 `(1,180,85)`。这是照片颜色对照，不是把 JPEG 读数当成帧缓冲的原始 ARGB。

**从照片到执行位置：** 照片提供的是可见色块，不是寄存器转储或镜像哈希。镜像身份来自上述唯一一次发送及其 FAT 回读；在这份内核中，只有首核通过 `SCTLR_EL1.M == 1`、MAIR 检查和全部 68 页的 EL1 阶段一写翻译检查后，才会进入 `0xfffffff0074165ec` 的青格渲染器。可见青格把实机执行下限定位到它的像素写 `stp w12, w12, [x14], #8`（链接地址 `0xfffffff00741661c`）。屏上的 `CurrentEL` / `SCTLR_EL1` 文字是加载器交接前的输出，并非 XNU 此时的实测寄存器值。

渲染器按设计在写完后自旋；照片不能给出拍摄瞬间的 PC，也不表明发生了异常。这个镜像不沿首核路径继续到 `arm_init`，不能由此声称根卷挂载或用户态启动。下一项独立实验才是验证从汇编交接到 C 入口。

## 如何读屏

- 红、洋红、蓝、橙、灰是对照已有的五格；灰格在写 `SCTLR_EL1` **之前**。绿色横条来自加载器。
- 此实验保留原五格，新增的只有灰色右侧的**青色**（像素 `0xff00ffff`，x=576..639、y=0..63）。冷路径成功后停住供拍摄，不继续测试 C 入口，也不改变看门狗。
- 有对应本次镜像和本次发送的独立屏幕证据，才能报告第六格。缺失不能区分前置检查拒绝、切换/取指失败、写翻译校验失败或面板没有呈现；不是故障 PC。`fastboot` 回执更不能代替屏幕证据。

## 输入边界

本次参照使用 UniXNU 核心 `662ed7e2a117301dc8d75b5564218fd5282151c9`、21H461 / Darwin 23.6.0、arm64 subtype 0。配置声明的 Apple XNU 修订是 `d8b80295118ef25ac3a784134bcf95cd8e88109f`；本地引用是重建的 `92b7fe460ccbfdf090dc38eb7c4c9da474b0a77f`，不要把后者冒称为 Apple 提交。62 项原顺序（最后是五格补丁 `f0992c15…`）后才追加实验补丁 `451accaeb5b9d1b202de45e95b19bd0de0d6a22c902ccd0d4eeb44f911ddf4fe`。主机比较的基准是从实机对照 FAT 提取的 `c1095b4c…`，不是另一个输出目录里碰巧同名的文件。

打包器本身做了独立正对照：从照片所对应的 Android 镜像取回 FD、追加的 Android DTB 和原 FAT，不做任何替换，重新调用上游 `unixnu bootimg`。得到的 **85,413,888 字节**与归档逐字节相同（SHA-256 `4c9e37ec516872072efcc4649cfbd0402e48b6d25311eb6168d0277ca7d8d2ef`），FAT 内仍是五格真件。这证明对照运输段能复现，不是新内核已经在手机执行的证据。

## 映射与证据边界

[增量补丁](odin-cold-isb.patch)在 mark3 后、原生 `dsb ish` 前检查首核路径，用已分配页的上界 `x2`、两个根页之后的第一张 V=P L2 表、完整的 L1[3] table 描述符及 `x23` 对应的原生 identity block 交叉验证表的身份。它只在 L2[0x153] **全零**时写入一个描述符 `0x00600000ea600605`：2 MiB、EL1 RW、AF、Outer Shareable、Normal NC、PXN/UXN。遇到冲突直接停住，不覆盖或另分配表。

保留原生 `MSR SCTLR_EL1,x0; ISB`；暖路径从新代码直接跳回原流程。冷路径读回 `SCTLR_EL1.M` 和 `MAIR_EL1` 的第 1 项，然后对 `0xea600900..0xea64311f` 所覆盖的全部 68 个 4 KiB 页执行 `AT S1E1W; ISB; MRS PAR_EL1`。只有全部无 fault、输出页与输入页一致、`ATTR=0x44`、`SH=2`，才开始画青格。灰格和青格覆盖同一组页，但处于不同翻译状态。这里检验的是 **EL1 阶段一写翻译**；若 EL2 启用了阶段二，返回地址是 IPA。它不是对 EL2、外部总线或显示扫描的独立测试，也不把缺色当作指定指令的故障。

## 复核流程（本地合法取得的输入）

1. 在**单独的板级副本和输出目录**中，在 `[kernel].patch_series` **末尾追加** `device:experiments/cold-isb/series`。保留四个原有条目。用[上游构建流程](https://unixnu.com/building)核对 21H461、`odin_defconfig` 和最终补丁顺序。先用 `scripts/package.sh --no-deps --check --os ipados-17.7.11-21H461` 检查已准备好的输入；再用 `unixnu kernel` 编译及正常预链接，**不要** `--skip-prelink`。
2. 取实机五格对照的 FAT 内核和历史 `031e…` 负例。下列命令在板仓库根目录执行，`LINKED` 是这次真实预链接的 Mach-O，`CONTROL` 是实机对照启动镜像。需要 Python 3.11+ 和 mtools。

   ```sh
   ex=experiments/cold-isb
   export ODIN_FIVE_KERNEL="$FIVE_KERNEL"   # 只接受实机对照的 c1095b4c… 内核
   python3 "$ex/check.py" "$LINKED"
   python3 "$ex/test_check.py" "$LINKED" --control "$FIVE_KERNEL" --rejected-kernel "$REJECTED_KERNEL"
   python3 "$ex/test_image.py" "$CONTROL" --rejected-kernel "$REJECTED_KERNEL"
   python3 "$ex/image.py" prepare-fat "$CONTROL" "$LINKED" "$WORK/probe.fat" > "$WORK/payload-receipt.json"
   ```

3. **固定其余变量。** [制卷与回读工具](image.py)从对照取 80 MiB FAT，仅替换 `kernel.macho`（以及 FAT 记账）。它不重新生成带随机种子的 ADT。用上游 `unixnu bootimg`，显式传同版 `--uefi`、对照的 `--fd`、追加的 Android `--dtb`、`--ramdisk "$WORK/probe.fat"` 和 `--output "$WORK/boot.img"`，不要更换固件或启动参数。

   ```sh
   python3 "$ex/image.py" verify "$WORK/boot.img" "$LINKED" \
       "$WORK/boot.json" "$WORK/payload-receipt.json"
   python3 "$ex/test_image.py" "$CONTROL" --rejected-kernel "$REJECTED_KERNEL" \
       --final "$WORK/boot.img" "$LINKED" "$WORK/boot.json" "$WORK/payload-receipt.json"
   ```

   这一步从**最终镜像**解析 Android v1、4096 字节页和 legacy ID，分离 gzip 中的 192 字节 BootShim / **3 MiB** FD 以及追加的 Android DTB；在 `0x175000` 的 FAT 重新列目录、提取 Mach-O、ADT 和完整菜单，解析默认 XNU 入口与 `-v serial=3`。代码检查器再次运行在提取的文件上，并与独立的链接产物、boot 清单和制卷回执比对。上游打包清单 `boot.json` 的 `kernel_sha256` 对应固件运输段；它既不是 Android v1 头中的 legacy ID，也不是 FAT 内 XNU 的 SHA-256。

这些脚本不会发送镜像、刷分区或访问发布凭证。头、FAT、代码三者之一不合格即不得上机。仓库不分发预链接内核、固件卷、ADT 或启动镜像。
