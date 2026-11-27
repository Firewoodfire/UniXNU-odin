# 21H461：五块实机对照与撤回的 MMU 后探针

本页只报告 Xiaomi MIX 4（`odin`）这一次测试。镜像通过 `fastboot boot` 临时启动，没有刷分区。`Booting OKAY` 是传输回执，而不是内核运行证明。

| 对象 | SHA-256 | 证据与结论 |
| --- | --- | --- |
| 04:22 对照启动镜像 | `4c9e37ec516872072efcc4649cfbd0402e48b6d25311eb6168d0277ca7d8d2ef` | 照片依次可见红、洋红、蓝、橙、灰五块。 |
| 对照镜像 FAT 内的内核 | `c1095b4c3967ad05ee3d1415e3b1c8de4e5fb895bde694fdfcaeeff96f96081a` | 灰色 mark4 在 `0xfffffff007416470`；`MSR SCTLR_EL1,x0` 在 `0xfffffff0074164cc`。已越过旧入口卡点，**未证明开启 MMU 或进入 C**。 |
| 上述实机照片 | `def90077eadab63869db2444f64e961d432976d2824df64b90dd72a5482d83e0` | 与操作者的“五块”观察一致。绿条与 `SecurityLock` 文字本身不是 XNU 检查点。 |
| 后续候选内核（拒绝） | `031e68771ee54917b8dc1710ebc0978855cd7a8131851f44b3426e0a8352e430` | 只完成编译和预链接。校验失败，未发到设备。源码见历史提交 `c19ec39`，不在默认补丁中。 |

## 为什么没有把 031e 上机

1. **映射被跳过，绘制却不会被跳过。** 照片中的物理 load 是 `0xeca7c000`，面板是 `0xea600000`：在本内核的 4 KiB 引导页表中，两者同属 L1[3]，但 L2 索引分别为 `0x165`、`0x153`。已有 L1 表项不是已有面板映射。候选在 `0xfffffff0074163c8` 执行 `cbnz x11,…6434`，恰好在该 L1 槽非空时越过整段建表。随后 `MSR/ISB` 后的绘制仍会在 `…6580` 向面板写入。若该叶没有映射，**探针自身**就可能触发异常；第六块缺席不能证明是哪条 MMU 指令失败。该写入也未区分冷启动与其他进入 `common_start` 的路径。
2. **脚本和二进制说的是不同的东西。** 真件只有 `_odin_entry_mark0..5` 加 `_odin_c_entry`；画第七格的是 C helper，并没有 `_odin_entry_mark6`。旧检查器首先因这个不存在的符号退出 1。即便改符号，实际 `movz` 是 `0xd2bd4c09` 而非它查找的 `0xd2a1d4c9`；分支用的是 `x11`，倒数用的是 `subs`，旧掩码也不匹配。仅找到一条 `str` 不能证明目标叶已建立。两个新增标记的实际像素分别是 `0x00ffffff` 和 `0xffffffff`，不能预设能读成两种不同的 RGB 颜色。
3. **C 入口被探针改变了。** `extern void odin_c_entry(...)` 插在原来的 `__startup_func` 和 `arm_init` 定义之间，属性不再附于原函数。本次实验不应同时改变入口声明和地址布局。
4. **发布回执也不可用。** 实际 `payload_kernel_sha256` 在 payload 清单，不在 boot 清单；后者也无 `ramdisk_offset`。旧生成器在归档的真实清单上报 `KeyError`。它还会把 WSL 绝对路径交给 Windows 的路径检查。实验的打包、回执和设备发送入口已停用，不能靠放宽检查器继续。

## 如何复核

从 04:22 的构建记录恢复的[默认补丁](../patches/xnu/odin-early-entry-markers.patch) SHA-256 是 `f0992c151c1dcf970e5f43bb1d7aa0bcb3a19a3e7df64dd009bc9a2f2045f14c`。默认系列不改 `arm_init`、引导映射或异常向量。有归档镜像的维护者可在 Linux 上运行下面的只读回归（需要 Python 3 和 mtools）：

```sh
python3 scripts/test-odin-entry-milestone.py /path/to/Mu-odin-entry-control-4c9e37ec5168.img \
  --rejected-kernel /path/to/031e/kernel.macho
```

下一次实验只回答一个问题：冷启动能否越过原生 `MSR SCTLR_EL1; ISB`。如果选择面板报告，必须先验证实际 L1/L2 叶、跨度、写权限、内存属性与翻译结果；报告不可用时绝不盲写。C 入口留到另一次实验。这里只接受有照片、寄存器或其他独立运行证据的突破。
