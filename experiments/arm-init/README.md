# 21H461 · 首核是否进入 `arm_init`？

**本轮结论：一次临时启动后，面板出现青格右侧独立的黄色第七格。** 首核从原生 `ret x30` 进入了真实的 C 函数 `arm_init`，在函数内重新检查 68 页写翻译后画出黄格，再按设计自旋。没有刷写任何分区，没有重试；`arm_init` 之后仍未验证。

此实验只验证**从早期汇编进入真实的 C 函数 `arm_init`**。它不是普通启动配置。对照是[已实拍青色第六格的镜像](../cold-isb/README.md)，SHA-256 `9dc1c23436356bad47abb975fffe6a61aa5c3258c366c0032c137d766205eb71`；FAT 内核 `2ba571231b42fba3d606c4a7fa8914cad62e30fce2111a7bc446d1cb43e7b493`。保持默认五格配置、六格补丁及原有门禁不变。[板级、色块方法、固件与内核上游致谢](../../README.md#来源与致谢)。

本轮已用同一套上游 `unixnu bootimg`、原 FD、Android DTB 和未改的 80 MiB FAT 逐字节复现上述 **85,413,888 字节**的六格对照；这是打包阳性对照，不是再次上机。板级 17 套主机测试通过，没有据此提升外设的实机状态。

## 为什么第一版没有发送

第一版 R1 正常预链接出了 `c3a2497b94b0d688795d3e605f785c3afa49d141fd6e1440989a0546f8c7019f`。编译对象中三个具名标签紧跟在 `arm_init+0x34` 之后；**普通链接后的机器码已经不是这样**。`_arm_init` 位于 `0xfffffff0079de258`，函数符号的实际长度只剩 `0x34`：保存栈保护值之后没有跳转，下一条已是 `_io_map_init` 的前序。黄色像素写却在 `0xfffffff00740b1c0`。预链接保留了这个错误布局。即使能搜到全部黄色画格指令，这个内核也不能验证 C 入口；它被拒绝，未制作待发送镜像、未上机。

原因是内核的 `__startup_func` 为冷函数，而内联汇编的三个具名 `N_ALT_ENTRY` 标签在该链接器中成了独立排序单元，没有继承函数的冷属性。R2 不再导出任何 C 内部标签，只用汇编器局部数字标签；检查器必须在真正 `_arm_init` 的函数边界内从实际指令定位黄色写，不能靠给地址命名获准。

## R2：最终机器码的位置

R2 按顺序应用 64 项补丁，正常以 `-0x1000000` 预链接，内核 SHA-256：`d5666650067ebb78b59e05a40b083ba71481c6eafaf4cb1cabf795bdb9d4cc91`。青格成功分支位于 `0xfffffff007416638`，跨过仍自旋的 `0xfffffff00741663c`；首核原生 `ret x30` 位于 `0xfffffff007416670`。`x30` 指向真正的 `_arm_init` 起点 `0xfffffff0079dd258`。

最终内核中，`_arm_init` 的函数长度为 `0xb90`（六格原函数 `0xad0` + 内联探针 `0xc0`）。经过 `0x34` 字节的原生 C 前序，自然顺序执行到 `0xfffffff0079dd28c` 的检查，逐页 `AT S1E1W` 在 `0xfffffff0079dd2b8`。黄色渲染段位于 `0xfffffff0079dd30c`，实际像素写 `stp w12, w12, [x14], #8` 在 **`0xfffffff0079dd32c`**，`dsb sy` 后的自旋在 `0xfffffff0079dd348`。这些是链接地址，不是从手机取得的 PC。

普通链接与最终预链接产物中，整个 `0xb90` 字节 C 函数逐字节相同，函数片段 SHA-256 为 `35683724675187b4c3996e00db6af819c9a0d167c5b756eb94d3552cf4ff13d5`。真实 R2 正例通过，[回归测试](test_check.py)的 **328 个负例全部被拒绝**，其中包括第一版真件、改变其摘要、隐藏三个内部标签、伪造函数边界或 LR 的版本，以及旧拒绝路径被错误放行的变异。

## R2：镜像与实机记录

| 已核对的对象 | 结果 |
| --- | --- |
| Android v1 启动镜像 | 85,413,888 字节，SHA-256 `24390f353fbbd881a3867ec86fffa25ef1645f8971fb83a24f0961c64bfc33ef`；传统 Android ID `30694ff2fd11b5a7a7b68ab82af5bbaacb10724a`。 |
| 最终文件及实际待发送副本 | 各自在 `0x175000` 读取 80 MiB FAT，SHA-256 都为 `9160f8147ad8cdba0f66782dc1677184c98ca517b45726b4adc88782ac5506ab`；各自提取默认菜单选中的 XNU，均为独立链接的 `d5666650067ebb78b59e05a40b083ba71481c6eafaf4cb1cabf795bdb9d4cc91`，机器码验收结果一致。 |
| 保留与反例 | 固件、Android DTB、ADT、菜单与 `-v serial=3` 未变。将六格、五格、`031e…` 或错位 R1 真内核换入测试副本，即便重算正确的 Android ID，也不能冒充 R2；错误清单、ADT/菜单变更及额外 FAT 文件同样被拒绝。 |
| 临时启动 | **一次。** 2026-11-28 12:02，目标在 `fastboot` 中被确认是 `odin` 后，用这份冻结镜像执行 `fastboot boot`：`Sending 'boot.img' (83412 KB) OKAY [2.819s]`、`Booting OKAY [0.303s]`，总 3.973 s，`rc=0`。此前的只读枚举超时没有占掉这次发送。 |
| 实机执行 | **面板照片确认七格。** 红、洋红、蓝、橙、灰、青之后，青格右边另有独立的黄色方块，正是 `mark6`；照片 SHA-256 `14efd5eca713afff380b3a2e03bf376bba32c1ec47c67eb81605bb00d2679607`（保留私有）。 |
| 未验证 | `arm_init` 的返回与后续初始化、内核 VM、根卷、用户态和界面。黄格按设计自旋，因此这张照片只说明探针之前的路径成立。 |

## 这张照片量到了什么

七格等宽排成一排，按帧缓冲 x 每 64 像素一格、从 `x=256` 起排：红 256、洋红 320、蓝 384、橙 448、灰 512、青 576、**黄 640**。这与六格对照完全相同，只是多出第 7 格；黄格是唯一的不透明黄色（`0xffffff00`），在照片中位相约 52°、饱和 0.714，明显区别于左侧青色（约 184°）和加载器绿条（约 110°）。

照片里第 5 格偏粉，因为前摄挖孔正好压在那格上；它的饱和度是七格中最低的（0.248），位置与六格对照的灰格一致，所以仍是灰格，不是新增颜色。

黄格能出现，说明整条路径都成立：原生 `ret x30` 确实交接到 `_arm_init`，编译器前序（含栈保护值写回）执行了，探针在函数内对 68 个页面逐一执行的 `AT S1E1W` 复查全部返回可写、同一输出页、`ATTR=0x44`、`SH=2`，之后才写黄格。任何一项失败都会直接自旋而不写新像素。

## 怎样读这一次的屏幕

红、洋红、蓝、橙、灰、青是已有的六格；要找的是**青格右边独立的第七个黄色方块**（`mark6`，不透明 `0xffffff00`，帧缓冲 x=640..703、y=0..63）。绿条和下方寄存器文字是加载器输出。成功显示黄色时程序按设计停住，不测试 C 的后续初始化。只看见青色，不能区分原生交接、C 的栈/编译器前序、探针自身拒绝或显示没有呈现；不能据此断言 `ret` 失败或 `arm_init` 从未被调用。

## 检查点放在哪里

[增量补丁](odin-arm-init.patch)在六格版本上只放行一条成功路径：画完青格并执行原来的 `dsb sy` 后，跳过仍为自旋的拒绝点，回到原生 continuation。建表、青格检查的所有失败路径和暖核原路均保留。首核原先就用 `x30` 保存 `_arm_init` 的内核虚拟地址；交接前把启动参数地址 `x20 + x22 − x23` 放入 `x0`，然后 `ret`。没有把间接交接换成调用诊断函数，也没有在汇编调用点提前画黄格。

黄色探针是 `osfmk/arm/arm_init.c` 原始函数体内的内联汇编，不替换函数。它再次读回 `SCTLR_EL1.M` 和 `MAIR_EL1[15:8]`；在**此时的翻译状态**下，从首字节 `0xea600a00` 到末字节 `0xea64321f`，对跨过的 68 个 4 KiB 页分别执行 `AT S1E1W; ISB; MRS PAR_EL1`。只在全部可写、输出页相同、`ATTR=0x44`、`SH=2` 后画黄格。检查失败直接自旋，不写新像素。若有第二阶段翻译，阶段一的输出是 IPA；这不是通用内存映射或完整的显示驱动测试。

## 从源到最终镜像的复核方法

使用本地合法取得的输入、UniXNU 核心 `662ed7e2a117301dc8d75b5564218fd5282151c9`、`ipados-17.7.11-21H461`、`odin_defconfig`。只在**独立板仓库副本**的 `[kernel].patch_series` 末尾依次追加 `device:experiments/cold-isb/series`、`device:experiments/arm-init/series`；后者是第 64 项补丁，不要替换默认列表。按[上游构建文档](https://unixnu.com/building)用板包 `scripts/package.sh --no-deps --check --os ipados-17.7.11-21H461` 核对顺序，再用 `unixnu kernel` 正常编译、预链接。不改看门狗、异常向量、启动参数或分区。

从板仓库根目录运行（Python 3.11+、mtools）。`SIX_IMG` 是实拍六格镜像，`LINKED` 是本轮独立预链接产物。五格、六格及历史拒绝件不能冒充新候选：

```sh
ex=experiments/arm-init
export ODIN_SIX_KERNEL="$SIX_KERNEL" ODIN_FIVE_KERNEL="$FIVE_KERNEL"
python3 "$ex/image.py" control "$SIX_IMG"
python3 "$ex/check.py" "$LINKED" --control "$SIX_KERNEL"
python3 "$ex/test_check.py" "$LINKED" --control "$SIX_KERNEL" --five "$FIVE_KERNEL" --rejected-kernel "$REJECTED_KERNEL" --split-kernel "$SPLIT_R1_KERNEL"
python3 "$ex/image.py" prepare-fat "$SIX_IMG" "$LINKED" "$WORK/probe.fat" > "$WORK/payload-receipt.json"
```

用上游 `unixnu bootimg` 与原六格的确切 FD、追加的 Android DTB 和刚准备的 FAT；不要重新生成 ADT 或菜单。最后分别读取**生成的镜像和实际发送副本**，而不是只验证松散文件：

```sh
python3 "$ex/image.py" verify "$WORK/boot.img" "$LINKED" "$WORK/boot.json" "$WORK/payload-receipt.json"
python3 "$ex/test_image.py" "$SIX_IMG" --control "$SIX_KERNEL" --five "$FIVE_KERNEL" --rejected-kernel "$REJECTED_KERNEL" --split-kernel "$SPLIT_R1_KERNEL" \
  --final "$WORK/boot.img" "$LINKED" "$WORK/boot.json" "$WORK/payload-receipt.json"
python3 "$ex/image.py" verify "$SEND_COPY" "$LINKED" "$WORK/boot.json" "$WORK/payload-receipt.json"
```

[机器码检查器](check.py)比较实际 A64 指令与冻结的六格真件；[镜像检查器](image.py)读取 Android v1 容器、固件运输段、FAT 实际选择的 XNU/ADT/菜单及启动参数，再对提取的 XNU 运行同一机器码检查。机器码和镜像检查是主机证据，`fastboot` 日志是传输证据；只有与这次镜像相符的独立面板观测或轨迹，才能报告进入 C。仓库不分发启动镜像或私有实机材料。
