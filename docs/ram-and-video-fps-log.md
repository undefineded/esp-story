# RAM 精简与视频帧率排查记录

2026-11-30 ~ 12-01 一轮上机记录，两件事接在一起做：

1. 按《ESP-Story V2 固件优化与迁移建议》第一部分做内存精简；
2. 精简完之后试视频，用户报「内嵌音频卡顿」，于是把它查到底。

两件事的共同结论有点反直觉：**内部 RAM 已经不是瓶颈了（空闲 187 KiB），真正卡住的是每帧的吞吐**。
保留过程是因为这一轮踩的坑，一半在代码语义、一半在调试基础设施，都会再遇到。

---

## 一、RAM 精简：做了什么，量到什么

### 1.1 落地的四项

| 文档条目 | 做法 |
|---|---|
| §3.1 消除视频目录深拷贝 | `Video::LibraryCache` 发布 `shared_ptr<const Video::Catalog>` 快照，播放页只持快照 + 索引 |
| §3.2 故事列表轻量引用 | `Catalog` 增加派生的目录树（`directories`/`children`/`directory_order`），`entriesAt()` 全表扫描删除 |
| §5 虚拟列表 | 新增 `components/app/include/virtual_list.h`，故事页与视频页共用，无行数组 |
| §6 显式 PSRAM 分配 | `Storage::PsramAllocator` / `PsramVector`，Catalog 各表与 `Playlist::indices_`（`size_t`→`uint16_t`） |

顺手修的：`TrackListPage` 原来**每个可见行都把整个播放列表拷一份**（最多 2000×4 B/行），
并顺带 O(N) 搜 id 求全局下标；现在 `playlist().at(delta)` / `indexAt(delta)` 零拷贝。

### 1.2 静态占用

```
DIRAM   157 851 -> 157 147 B   (-704 B，全在 .data：页面单例对象)
  .bss   29 968 -> 29 968
  .data  26 520 -> 25 816
Flash   2 700 741 -> 2 705 801 B (+5 KB 代码)
```

静态几乎没变，因为真正省的是**运行时的页面级副本**，链接期看不出来。

### 1.3 启动各阶段（烧录后首次启动，直接读串口）

```
I (904)  app: app task start: internal=260819 largest=114688 psram=8386088
I (1174) app: after display:  internal=253695 largest=102400 psram=8074784
I (1174) app: after fonts:    internal=253695 largest=102400 psram=8074784
I (1214) app: after ble:      internal=206215 largest=98304  psram=8046268
I (1254) app: after boot screen: internal=206187 largest=98304
I (1334) app: boot: before media index: internal=192635 largest=98304
I (1694) app: media index loaded: 285 tracks, 656 stories
I (1694) app: after media index: internal=192671 largest=98304 psram=7699052
I (1704) app: after session restore: internal=191903 largest=98304 psram=7697940
```

两个可直接读出来的结论：

- **索引加载前后只差 +36 B**（192 635 → 192 671）。目录字符串早在 PSRAM（`ExtmemWindow` 的功劳），
  这一轮省的是页面副本，只有真正进出页面才体现。
- PSRAM 在索引阶段掉了 **295 548 B ≈ 288 KiB**，和之前记录的「目录 290 KB 进 PSRAM」一致。

### 1.4 视频起播时的内部 RAM

```
I (49451) video: list scan: 208 entries in 295ms
I (51771) video: after decoders:     internal=155987 largest=98304
I (51771) video: after pools:        internal=155435 largest=98304
I (51771) video: after i2s:          internal=131931 largest=86016
I (51771) video: after audio render: internal=131843 largest=86016
I (51771) video: after video render: internal=131615 largest=86016
I (51781) video: after player init:  internal=130423 largest=86016
I (51781) video-perf: request=1 stop=9ms setup=10ms run=4ms heap=128823 err=-
```

对照 11-25 的记录（同一块板、同一段视频）：I²S 起播后 **41.9 KB**、播放期最低 **57.3 KB**。
现在是 **130.4 KB / 128.8 KB**，最大连续块从 10 240 升到 86 016。

> 口径提醒（独立 Review 指出，已采纳）：128 823 B 是**起播快照**，不是整段播放的**历史最低值**；
> 而旧的 57.3 KB 是历史最低值，41.9 KB 与 57.3 KB 还可能来自不同的优化阶段。
> 所以这三个数不能直接相减算净收益。要量化本轮贡献，得用**同一构建配置、同一素材、
> 同一操作序列**重记一遍内部 Heap / DMA Heap / 最大连续块 / 历史最低值。

I²S 环本身花了 23 504 B（155 435 → 131 931），与 12×480×4 的理论值吻合。
（这里原写「说明一次就拿到连续块」，不准确：驱动是按 `dma_frame_num` 分配 12 个缓冲 + 描述符，
不要求一整块连续内存。）

### 1.5 内部 RAM 到底谁在用

| 类别 | 大小 | 主要构成 |
|---|---:|---|
| 静态 `.bss`+`.data` | 54.5 KiB | `g_playback` 10.1 KB、`s_band` 5 KB、BLE 事件/接收 5.3 KB、中断栈 3 KB、lwIP ~1.2 KB |
| 早期 IDF 初始化 | 18.8 KiB | PSRAM/VFS/事件循环/esp_timer |
| app 主任务 | 16.3 KiB | 16 KiB 栈 + TCB（必须内部，写 flash 时不能用 PSRAM 栈） |
| BLE | **46.4 KiB** | 控制器 + 协议栈缓冲（NimBLE 主机堆已在 PSRAM） |
| 显示 | 7.1 KiB | 其中 SPI 中转 `320×8×2×2 = 10 KiB`，建画布时另有约 3 KiB 释放 |
| FRAM/NFC/SD/I²C 服务 | 13.2 KiB | |
| 媒体索引 | 0.04 KiB | |
| **空闲** | **187.4 KiB** | |

### 1.6 各时间点的剩余 RAM（含重复进出视频）

两次独立冷启动完全一致，说明启动路径是确定的：

| t (ms) | 阶段 | internal | largest | psram |
|---:|---|---:|---:|---:|
| 905 | app task start | 260 819 | 114 688 | 8 386 088 |
| 1 175 | after display | 253 695 | 102 400 | 8 074 784 |
| 1 215 | after ble | 206 215 | 98 304 | 8 046 268 |
| 1 705 | after media index | 192 671 | 98 304 | 7 699 052 |
| 1 715 | after session restore | 191 903 | 98 304 | 7 697 940 |

进入视频的六个阶段，按「第几次打开」排：

| 会话 / t (ms) | 打开次序 | after decoders | after pools | after i2s | after player init |
|---|---:|---:|---:|---:|---:|
| s3 / 51 771 | 1 | 155 987 / 98 304 | 155 435 / 98 304 | 131 931 / 86 016 | 130 423 / 86 016 |
| s4 / 76 806 | 1 | 155 899 / 98 304 | 155 347 / 98 304 | 131 843 / 86 016 | 130 335 / 86 016 |
| s5 / 30 996 | 1 | 155 883 / 98 304 | 155 331 / 98 304 | 131 807 / 86 016 | 130 299 / 86 016 |
| s6 / 13 939 | 1 | 155 719 / 98 304 | 155 167 / 98 304 | 131 663 / 86 016 | 130 151 / 86 016 |
| s6 / 36 959 | **2** | 155 435 / **73 728** | 154 871 / 73 728 | 131 375 / 73 728 | 129 875 / 73 728 |
| s7 / 12 869 | 1 | 155 567 / 98 304 | 155 027 / 98 304 | 131 523 / 86 016 | 130 027 / 86 016 |
| s7 / 127 329 | **2** | 155 275 / **73 728** | 154 735 / 73 728 | 131 255 / 73 728 | 129 759 / 73 728 |

（每格是 `internal 空闲 / largest 连续块`。）

同一次开机内两次打开（s6、s7 各一次，互相独立复现）：

| | 第 1 次 | 第 2 次 | 差值 |
|---|---:|---:|---:|
| internal 空闲 | 130 027 | 129 759 | **−268 B** |
| largest 连续块 | **86 016** | **73 728** | **−12 288 B** |

**空闲只少了 268 B，最大连续块却少了 12 288 B（正好 12 KiB）**——这不是泄漏，
而是**碎片化**：第一次播放期间有约 12 KiB 的东西驻留下来，把原本连续的块切开了。
它会一直留到下次重启。至于那 12 KiB 具体是什么（任务栈还是某个池），**目前没有证据**，
需要 heap tracing 才能确认，`GMF 任务栈`只是形态上像。

影响面要说准确：I²S 的 12 个 1920 B 数据缓冲 + 描述符合计约 23 KiB，
但**并不要求一整块连续内存**——驱动按 `dma_frame_num` 逐个分配。
11-25 那次的真实报错是 `i2s_alloc_dma_desc(541): allocate DMA buffer failed`，
失败的是描述符分配，不是「23 KiB 拿不到」。
所以连续块缩小目前还不致命，但如果每轮播放都再切一刀，早晚会切到分配不出来的程度。
**连续块比空闲量更值得盯。**

缺口：以上都是**阶段点**采样，播放期间没有周期数据，所以「越播越久 RAM 是否继续下降」
这件事目前**没有证据**。诊断版已把 `internal / largest / psram` 加进那条 2 秒日志：

```text
video-ui: draw n=.. avg=..ms max=..ms gap_avg=..ms gap_max=..ms present=../..
          internal=131255 largest=73728 psram=7697940
```

下次上机可以直接看这条曲线有没有斜率。

---

## 二、踩坑（RAM 部分）

### 2.1 绘本故事的文件夹不是目录（这一轮最贵的坑）

第一版目录树把每个故事的 `directory` 都当成目录节点，结果 `/story/group/book`（绘本故事）
变成了一个**要多按一次才能进去的文件夹**，而旧版是把它当一行故事直接播。

旧代码的判定藏在 `entriesAt()` 里：取 `story.directory` 相对 base 的剩余部分，
**剩余部分没有 `/` 就是故事行，有 `/` 才是子目录**。

正确的模型是：**故事对象**指的是绘本故事的文件夹、音频故事的 MP3 文件，
列表行属于**故事对象的父目录**。

```cpp
// components/media/media_library.cpp
std::string listingDirectory(const Story& story) {
    const std::string& object = story.kind == StoryKind::Illustrated ? story.directory : story.audio;
    const auto slash = object.find_last_of('/');
    if (slash == std::string::npos) return std::string();
    return slash == 0 ? std::string("/") : object.substr(0, slash);
}
```

副作用要一起考虑：一个文件夹**既可以是故事、又可以是容器**（`book` 是绘本，下面还有 `sub/`）。
这时它应该在父目录里出现两次——一次故事行、一次目录行。测试里专门钉了这条：

```cpp
// test/media_library_test.cpp
// A folder can be a story and a container at once ("book" is an illustrated
// story and also holds a sub-folder).
assert(g_node->child_count==2 && g_node->story_count==1 && g_node->descendants==3);
assert(snapshot->children[g_node->first_child].directory);       // 目录行在前
assert(!snapshot->children[g_node->first_child+1].directory);    // 故事行在后
```

### 2.2 `ExtmemWindow` 是全局阈值，不是 per-task

`heap_caps_malloc_extmem_enable()` 改的是全局阈值，原来的 RAII 窗口在**嵌套**时，
内层析构会把阈值提前恢复成 8192，外层剩下的构建就落回内部堆。改法是最外层才动阈值：

```cpp
explicit ExtmemWindow(std::size_t limit = 16) {
    if (depth()++ == 0) heap_caps_malloc_extmem_enable(limit);
}
~ExtmemWindow() {
    if (--depth() == 0) heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL);
}
```

同一个坑还有一半：这个类**不能跨任务**。文档里说的「改成显式分配器再删它」是对的，
这一轮只做到了容器（`PsramVector`），字符串还是靠它——因为 `std::string` 不能换分配器
除非全项目换类型，风险太大。

### 2.3 宿主机测试本来就是红的（三个独立原因）

**a. 编不过**：`catalog_extmem.h` 无条件 `#include "esp_heap_caps.h"`，
而 `tools/test_host.sh` 会用 g++ 编译 `media_library.cpp`。HEAD 上就是这样，
`media_library_test` 在宿主机根本跑不起来。加 `#ifdef ESP_PLATFORM` 提供空实现即可。

**b. 断言过期**：

```cpp
for (int i=0;i<301;++i) touch(root/"music"/(std::to_string(i)+".mp3"));
assert(library.scan(dir)==Media::ScanResult::LimitExceeded);   // 失败
```

`kMaxTracks` 早就从 512 提到 2000，301 个文件根本不会触发上限。用 HEAD 代码跑同样失败。
改成 `kMaxTracks+1` 个文件才真正测到上限。

**c. Windows 专有失败**：

```cpp
assert(browse.select(original,0,true) && browse.size()==1);   // 只放行"儿歌"分类
```

Windows 的 `readdir` 返回的是 GBK 字节，`Library::nursery()` 拿 UTF-8 的「儿歌」去匹配，
永远匹配不到。CI 在 Linux 上跑是对的，本机跑就会挂——**这类断言要标注平台前提**，
否则下次又会以为是自己改坏了。

### 2.4 `pushPage()` 会调用 `leave()`——别在 leave 里扔页面状态

```cpp
void pushPage(Page* page) {
    if (s_depth) s_stack[s_depth - 1]->leave();   // 出栈页面先 leave
    ...
}
void popPage() {
    s_stack[--s_depth]->leave();
    s_stack[s_depth - 1]->enter();                // 回来时重新 enter
}
```

第一版为了「及时释放快照」，在 `leave()` 里把 `catalog_`、`folder_`、选中行全清了。
结果从播放页返回时，视频列表跳回根目录第一行——因为 `enter()` 重新执行，
状态已经没了。

正确做法：**快照可以在 leave 里放，导航位置不能**。

```cpp
void leave() override {
    if (list_.count()) selected_ = static_cast<int>(list_.selected());  // 位置留下
    list_.reset();
    catalog_.reset();                                                   // 快照丢掉
}
```

### 2.5 `Display::present()` 在视频模式下是两遍 150 KB

读 `src/display.cpp` 才发现：视频模式下 `changedSpan(..., s_invalid || s_videoMode)` 强制全宽，
每帧 30 个条带都要「画布 → 内部 staging → SPI」。加上前面 `pushImage` 进画布，
一帧要过两遍 150 KB。这不是这一轮引入的，但它是后面「帧率上不去」的一部分背景，
先记在这里。

---

## 三、视频内嵌音频卡顿（第三轮）

### 3.1 症状，以及和第一轮的混淆点

- 播放 `/video/.fill/伊索寓言/下金蛋的鹅.avi`，**前几分钟正常，之后开始持续卡顿**；
- `docs/audio-video-bugfix-log.md` 里 11-05 那轮也是「视频音频间歇卡顿」，
  根因是**单次写入 100 ms 的 PCM 块 > 33 ms 的 I²S 环**，靠把环加到 130 ms 解决。

所以第一反应是「环又不够大了」。但这次的数据把它排除了。

### 3.2 三个计数器

诊断版固件（临时加的，每 2 秒一行）测三件事，分别对应三种可能的病因：

| 日志 | 位置 | 回答的问题 |
|---|---|---|
| `pcm: write calls=… blocked=… avg=… max=… frames=… realtime=…%` | `PcmOutput::write` | 音频写入是否把管线按住；供给是否达到实时 |
| `video: fb frames=…/s gap_max=…ms copy_max=…us` | `esp_video_render` 的 `writeFb` | 解码帧**到达**是否规律（与 UI 无关） |
| `video-ui: draw n=… avg=… max=… gap_avg=… present=…` | 播放页 `draw()` | UI 一帧画多久、多久画一次 |

`realtime` 是关键字段：`送出的音频秒数 / 墙钟秒数`。低于 95% 就说明 I²S 会欠载
（`auto_clear` 用静音补洞，听感就是断音）。

### 3.3 现场数据（同一段素材，只改帧率）

> 单位更正：下面日志里的 `present=46636ms/87097ms` 实际是**微秒**（46.6 ms / 87.1 ms），
> 早期版本把标签写成了 `ms`。`lcd.last_us` / `max_us` 本身就是微秒。已在提交
> `eb5fbb1` 改为 `present=%uus/%uus`。同理 `copy_max` 当时打印的是「最近一帧」而非窗口内最大值，
> 也已修正——引用旧日志里的这两个字段时，只能当作**抽样值**，不是峰值。
>
> 修正后的真实量级（同一台设备）：`present` 单帧 **35–62 ms、峰值 73–83 ms**；
> 150 KB 帧邮箱拷贝 **`copy_max` 19–22 ms**。也就是说显示链路比原先以为的 32 ms 贵一倍，
> 而邮箱拷贝也比最初测到的 7–9 ms 贵一倍多——这两项在 15 fps 的 66 ms 预算里已经占了大半，
> 是后续「帧邮箱零拷贝 / 视频直推」要解决的对象。

**原片 15 fps：**

```
I (161436) pcm: write calls=20 blocked=20 avg=72ms max=90ms frames=88200 realtime=99%   <- 片段起点
I (162166) video: fb frames=14/s gap_max=118ms copy_max=6827us
I (163576) pcm: write calls=15 blocked=5  avg=58ms max=78ms frames=66150 realtime=69%
I (164226) video: fb frames=9/s  gap_max=161ms copy_max=7094us
```

稳态（另一次采样，播放 2 分钟后）：

```
pcm: write calls=13 blocked=0 avg=0ms  frames=57330 realtime=62%
video: fb frames=9/s  gap_max=165ms
video-ui: draw avg=16ms max=34ms present=31975us
```

**转成 12 fps 后（整段 124 秒）：**

```
I (17279) video: fb frames=12/s gap_max=100ms copy_max=7230us
I (17379) pcm: write calls=21 blocked=21 avg=74ms max=87ms frames=92610 realtime=100%
I (19279) video: fb frames=12/s gap_max=92ms  copy_max=7902us
I (19469) pcm: write calls=21 blocked=21 avg=73ms max=90ms frames=92610 realtime=100%
```

同一段 124 秒里 `Write too slow reset rate control` **0 条**，`realtime` 全程 99–100%。

**转成 10 fps 后：** 同样 99–100%。

### 3.4 判别规则（这次真正用上的）

| 现象 | 含义 |
|---|---|
| `blocked ≈ 0`、`realtime < 95%` | **供给不足**：上游没喂够，FIFO/环再大也没用 |
| `blocked ≈ 调用次数`、`avg ≈ 块时长`、`realtime ≈ 100%` | **正常背压**：环是满的，这是健康状态 |
| `fb gap_max` ≈ 1000/fps | 解码帧率正常 |
| `fb gap_max` ≫ 1000/fps，`draw` 正常 | 解码/读卡供帧不足 |
| `draw`/`present` 尖峰 | UI 或 SPI 拖住了消费端 |

15 fps 时 `blocked=0`、`realtime=62%`——这是「供给不足」，和 11-05 那轮
`blocked≈97 ms` 的「块大于环」是两种病，加环没有意义。

### 3.5 时间线：先满帧、后掉帧——解码天花板被排除

同一段 15 fps 素材（`下金蛋的鹅`，124 s），一次完整播放里的取样（`session5.log`）：

| 时刻 | `fb frames` | `gap_max` | 状态 |
|---|---:|---:|---|
| 33.5 – 70 s | **15/s** | 80–97 ms | 满帧，`realtime` 99–104% |
| 72 s | 13/s | 139 ms | 开始掉 |
| 74 – 113 s | 11–12/s | 114–139 ms | 持续不足 |
| 115 s 之后 | **9–10/s** | 147–165 ms | `realtime` 62% |

```
I (33536) pcm: write calls=21 blocked=21 avg=69ms frames=92610 realtime=104%
I (45816) video: fb frames=15/s gap_max=81ms copy_max=7836us
I (55956) video: fb frames=15/s gap_max=80ms copy_max=9644us
I (70216) video: fb frames=15/s gap_max=96ms copy_max=10548us
I (72246) video: fb frames=13/s gap_max=139ms copy_max=10117us     <- 开始掉
I (114966) video: fb frames=9/s gap_max=155ms copy_max=9583us
I (161436) pcm: write calls=20 blocked=20 avg=72ms max=90ms frames=88200 realtime=99%   <- 片段起点
I (163576) pcm: write calls=15 blocked=5  avg=58ms max=78ms frames=66150 realtime=69%
```

**前 40 秒能稳定跑 15 fps，说明解码器本身做得到 15 fps**——所以「软件 MJPEG 解码只能到
12 fps」这个结论是错的，我在初版里就是把稳态的 105 ms 当成了固定成本。

真正需要解释的是：**为什么同一个文件，越往后越慢**。

### 3.6 曾经的强候选：读速随文件位置下降（已被 3.8 修正）

三条独立的观察指向同一个方向：

1. **渐进式**：15 → 12 → 9 fps，不是某个点突然断崖；
2. **与码率相关**：15 fps 需求 202 KB/s、12 fps 164 KB/s、10 fps 139 KB/s，
   而 12 fps 那版**同一段 124 秒全程 100%**——需求降 19% 就越过了那条线；
3. **缓冲解释不了**：530 ms 的 PCM 缓冲在 62% 供给下只能撑 `0.53/(1-0.62) ≈ 1.4 s`，
   撑不出「几分钟」。

最自然的机制是 **FAT 碎片**：25 MB 的 AVI 分散在卡上时，播放位置越靠后，
簇链跳转越多，有效读速越低。开头几十秒恰好还在连续区，所以满帧。

这也解释了为什么「PC 拷贝有 10 MB/s」不能作为反证：**PC 走读卡器 4-bit + 高速时钟，
设备走 1-bit @ 20 MHz**（`slot.width = 1`、`SDMMC_HOST_DEFAULT()`），理论 2.5 MB/s、
实测顺序读 0.7–1.2 MB/s；而且设备的读法是 AVI 小包读（日志里 `DATA_CACHE ... avail=1600`），
块越小、FAT 元数据开销占比越高。

**待验证**（下次上机）：

- 同一文件**头/中/尾**三处、4 KB 与 64 KB 块各读 4 MB，输出 KB/s，看是否成倍下降；
- 若确认，处置顺序是：重排卡上文件使其连续 → 仍不够则降帧率/降码率 → 新板换 4-bit SDMMC。

在拿到这个结果前，「读卡带宽随位置衰减」是本记录的首要候选，
「解码 CPU」只在稳态尾巴上仍有可能（需要 decoder 独立计时才能彻底排除）。

> **后记（3.8 修正了这一节）**：把同一段素材的逐包码率按 10 秒分桶后发现，
> 帧率的起伏**跟着内容码率走，而不是跟着文件位置走**——100–110 s 码率回落到 162 KB/s 时
> 帧率会回升，这是「单调碎片化」解释不了的。所以这里的「随位置衰减」猜测不成立，
> 正确的模型是「读卡有效带宽约 200 KB/s，被内容码率峰值击穿」，见 3.8–3.10。

### 3.7 为什么「PSRAM 还很宽裕」帮不上忙

15 fps 时 PSRAM 每帧要搬 5 趟 150 KB（解码输出、总线、邮箱、画布、present），
约 1.2 MB/帧 → **18 MB/s**；八线 80 MHz PSRAM 有效吞吐约 40 MB/s，利用率 45%，没打满。
瓶颈是 CPU 时间（105 ms）而不是空间。

而且缓冲开大反而有害：S3 只有 32 KB L1，几个 150 KB 的帧缓冲会互相踢 cache。

预解码整段更不可行：1866 帧 × 150 KB = **280 MB**。

真正有效的只有两条，都还没做：

- **帧邮箱零拷贝**（现在 `latest.publish()` 每帧 memcpy 150 KB，实测 7–9 ms），
  换双缓冲指针交换，省 7–9 ms 和 300 KB/帧 搬运；
- **视频直推上屏**（绕开 PSRAM 画布），省 `pushImage` 15 ms 和一次 300 KB 往返。

两条合计能把 105 ms 压到 75–80 ms——**仍然够不到 15 fps 的 66 ms**，
但能让 12 fps 从「贴着上限跑」变成有 5–10 ms 余量。

### 3.8 离线分析：帧率跟着内容码率走，不是跟着文件位置走

用 `ffprobe -show_entries packet=stream_index,pts_time,size` 把那段 15 fps 素材
（`下金蛋的鹅`，124 s）的逐包大小按 10 秒分桶：

| 时间段 | 视频码率 | 音频码率 | 同一时段的实际帧率（串口） |
|---|---:|---:|---|
| 0–10 s | 68 KB/s | 11.7 KB/s | 15/s |
| 10–20 s | 183 KB/s | 11.7 KB/s | 15/s |
| 20–30 s | 183 KB/s | 11.7 KB/s | 15/s |
| 30–40 s | 191 KB/s | 11.7 KB/s | 15/s |
| 40–50 s | 197 KB/s | 11.7 KB/s | 15/s |
| 50–60 s | 190 KB/s | 11.7 KB/s | 15/s |
| 60–70 s | 187 KB/s | 11.7 KB/s | 15/s |
| **70–80 s** | **230 KB/s** | 11.7 KB/s | **13/s → 11/s** |
| **80–90 s** | **224 KB/s** | 11.7 KB/s | 11/s |
| 90–100 s | 195 KB/s | 11.7 KB/s | 12/s |
| **100–110 s** | **162 KB/s** | 11.7 KB/s | **回升 10–11/s** |
| **110–120 s** | **242 KB/s** | 11.7 KB/s | **9/s（谷底）** |
| 120–130 s | 100 KB/s | 5.1 KB/s | — |

平均帧大小：前 60 秒 11.2 KB，后 60 秒 **14.2 KB**（+27%）。

三条对应关系：

1. **0–70 s 码率 ≤197 KB/s → 全程满帧**；70 s 码率跳 +23% → 当秒掉到 13/s；
2. **100–110 s 码率回落到 162 KB/s → 帧率回升到 10–11/s**。
   如果是「碎片化随位置单调恶化」，这里不该回升；
3. 谷底（9/s）正好落在 242 KB/s 的最高码率段。

**所以这不是「越播越慢」，是「哪一段画面复杂就掉到哪一段」。**
用户说的「前几分钟不卡」，其实是这段素材前 70 秒本来就轻（183–197 KB/s），
不是缓冲掩盖了赤字——这一点我在 3.6 里的推测是错的。

### 3.9 由此得到的模型

把读卡能力看成一个约 **200–210 KB/s** 的有效上限（与旧记录里「4 KB 小读 150–200 KB/s」吻合），
再看需求：

| 版本 | 平均码率（含音频） | 峰值段落 | 结果 |
|---|---:|---:|---|
| 15 fps q6 | 201 KB/s | 254 KB/s | 峰值段越过上限 → 掉帧、拖累音频 |
| 12 fps q6 | 164 KB/s | 207 KB/s | 贴着上限，但全程未越线 → 100% |
| 10 fps q6 | 139 KB/s | 176 KB/s | 有余量 |

12 fps 并非"安全"，它是**刚好压线通过**——换个更复杂的素材仍可能掉下来。
这也解释了为什么 12 fps 的 `fb gap_max` 会时不时到 98–107 ms（12 fps 的周期是 83 ms）。

把全库 208 个片段都算一遍（15 fps 实测，按 ×0.81 换算 12 fps）：

| 指标 | 15 fps | 换算 12 fps |
|---|---:|---:|
| 最小 | 104 KB/s | 84 KB/s |
| 中位 | 167 KB/s | **135 KB/s** |
| P90 | 194 KB/s | 157 KB/s |
| 最大 | 265 KB/s | **215 KB/s** |

换算后仍有 **16/208（7%）超过 165 KB/s**，最重的 5 个是：
`狼来了`（265→215）、`给猫挂铃铛`（239→194）、`臭美的乌鸦`（237→192）、
`芦苇与橄榄树`（236→191）、`蚂蚁和蚱蜢`（230→186）。

而这些还只是**平均**码率——前面测过同一片段平均 189 KB/s、峰值段 242 KB/s（+28%）。
所以 `狼来了` 这类片段的峰值可能仍在 270 KB/s 以上，**12 fps 对它们是压不住线的**。

处置建议（按代价）：
1. 先播 `狼来了` 验证（它已经在卡上、已是 12 fps），60 秒看 `realtime`——
   若它干净，说明实际上限比推算的高，全库都可以放着；
2. 若它仍卡，只对这 16 个重编码到 q10–12（约 −20% 码率），其余不动；
3. 兜底才是整体降到 10 fps（中位 112 KB/s）。

> **本节已被 3.11 推翻**：重内容单独播放（B，247 KB/s）并没有明显掉帧，
> 而同内容重写后 15 fps 全程正常。上面这套「带宽上限 × 内容码率」的模型只在
> **文件是碎片**的前提下成立——问题出在布局，不在需求曲线。保留是为了说明
> 当初为什么会得出这个结论（码率与位置同步变化，是个漂亮的巧合）。

### 3.10 q14 对照实验的局限（重要）

原计划用「同 15 fps、只降 JPEG quality」来分离解码与带宽，但**质量参数同时改变了码率和解码量**：
帧变大既多读字节，也多解码系数。所以 q14 只能回答「降低负载有没有用」，
**不能回答「瓶颈在读卡还是解码」**。

能真正分离的是这两条：

1. **同码率、不同读源**：把同一段压缩流放进 PSRAM，用内存输入适配器播（需确认
   esp_extractor 是否支持 RAM 源）；读卡被绕开而解码量不变——顺畅即证明是 I/O；
2. **同内容、不同物理布局**：把卡上文件整段重写为连续簇（或重新格式化后再拷），
   码率与解码量都不变，只有读速变——顺畅即证明是碎片/读速。

在拿到其中一条之前，**「读卡有效带宽约 200 KB/s 且被内容码率峰值击穿」是本记录的主结论**，
「解码 CPU」无法排除但已经不是首要嫌疑：0–70 s 那段 197 KB/s 能稳稳跑 15 fps，
说明解码器在同样的帧尺寸下是够用的。

### 3.11 决定性实验：同内容、同帧率，只改物理布局

前面几轮一直在换帧率、换码率，每次都不止一个变量。最后一个实验只改一件事：
把那段会卡的 15 fps 素材（`下金蛋的鹅`，25.7 MB / 124 s / 202 KB/s）用 `cp`
**重新写一份**到卡上（新写入，物理连续），内容、帧率、码率、解码量**全部不变**。

| | 原文件（卡上原有，可能碎片） | `F_15fps_full_fresh`（新写入） |
|---|---|---|
| 内容 / 帧率 / 码率 | 124 s / 15 fps / 202 KB/s | **完全相同（同一份字节）** |
| 播放结果（第 1 分钟） | 15 fps，`realtime` 99–104% | 14–15 fps，`realtime` 99–100% |
| 播放结果（第 70 秒后） | **掉到 11 fps，`realtime` 68%** | **仍然 14–15 fps，`realtime` 99–100%** |
| 全程 124 s | 9–12 fps，`realtime` 60–62% | **14–15 fps 走完，零告警** |

```
I (34509) ESP_PLAYER: parsed ... path="/sdcard/video/.fill/test/F_15fps_full_fresh.avi"
I (158049) pcm: write calls=21 blocked=21 avg=71ms max=89ms frames=92610 realtime=99%
I (159069) ESP_PLAYER_VIDEO_RENDER: Destroyed
```

整段 124 秒里 `blocked` 始终是 20–21/20–21（正常背压），`realtime` 没有一次掉到 99% 以下。

**结论：问题在卡上文件的物理布局，不在内容、帧率或解码。**

### 3.12 修正链与最终结论

这一轮先后得出过三个结论，前两个都被后来的数据推翻，记在这里避免再走回头路：

| 版本 | 当时的结论 | 被什么推翻 |
|---|---|---|
| 初版 | 软件 MJPEG 解码只到 12 fps | 同一段素材前 40 s 能跑满 15 fps（3.5） |
| 修正一 | 读速随文件位置单调下降（碎片） | 100–110 s 码率回落时帧率回升（3.8） |
| 修正二 | 读卡有效带宽 ~200 KB/s，被内容峰值击穿 | 重内容单独播放（B，247 KB/s）掉帧不明显；**同内容重写后完全正常**（3.11） |

真正的因果是：**旧文件在卡上是碎片的，读速随播放位置变差；重写后的同一份文件连续，读速稳定。**
内容和帧率之所以看起来相关，是因为它们恰好和“播放位置”同步变化——重内容集中在文件后段。

因此：

- **12 fps 不是必需的。** 昨晚的 12 fps 全库重转（每个文件都是「写临时名 + 重命名」）本身
  就把整个库重写了一遍，卡上现有文件很可能已经是连续的——它现在能稳定播放，
  **功劳有一半在“重写”，不一定是“降帧率”**。
- 想回到 15 fps：从 `out-fill` / `out-video-new`（15 fps 原始素材）重新写一遍卡即可，不需要改固件。
- 长期：卡上文件一旦被碎片化（反复删写、断点续传），同样的症状会再出现。
  **新增/替换素材后若出现“越播越卡”，第一个怀疑对象应该是文件布局，不是帧率。**

---

## 四、调试基础设施的坑

### 4.1 设备空闲 60 秒就进 deep sleep，USB 会直接消失

```
I (1703) power: idle policy: screen off 1 min, deep sleep 1 min (0 = off)
...
=== port lost: ClearCommError failed (PermissionError(13, ...)) ===
```

`CONFIG_STORYBOX_POWER_SLEEP=1`，唤醒脚是编码器的 A/B/SW（`kWakePins`）。
deep sleep 后 USB-Serial-JTAG 一起断电，`serial.tools.list_ports` 直接是 `no ports found`。
**第一次抓了 5 分钟只拿到启动日志，就是因为这个**——不是设备死机。

结论：抓日志的脚本必须能自动重连，并且提醒用户先把「设置 → 休眠」调成 0。

### 4.2 串口是独占的

上传工具占用 COM5 时，抓取脚本会连续报：

```
=== open failed: could not open port 'COM5': PermissionError(13, '拒绝访问。', None, 5) ===
```

两条流水线（抓日志 / 上传文件 / 烧录）不能同时开同一个口。

### 4.3 当前这版固件没编 USB 主机协议

```
$ python tools/upload_serial.py COM5 --dir /video a.avi
TimeoutError: 等待响应超时 (id=2)
```

`sdkconfig.h` 里没有 `CONFIG_STORYBOX_USB_PROTOCOL`，设备只会往 CDC 打日志。
要用 SBX4 上传必须换成 `sdkconfig.usb-product` 那套配置重新编译——
**所以在默认构建上，往卡里放文件只能拔卡**。

### 4.4 `idf.py` 在 Git Bash 下会静默不干活

```python
if __name__ == '__main__':
    if 'MSYSTEM' in os.environ:
        print_warning('MSys/Mingw is no longer supported...')   # 只警告，不调 main()
    ...
```

Git Bash 一定带 `MSYSTEM`，而且 `env -u MSYSTEM` 也去不掉（工具层会重新注入）。
表现出来是「`idf.py build` 只打印一行警告、退出码 0、什么都没做」。
**必须用 PowerShell + IDF 的 python 环境跑**：

```powershell
$env:IDF_PATH = "C:\esp\v5.5.3\esp-idf"
$env:PATH = "C:\Users\<user>\.espressif\python_env\idf5.5_py3.11_env\Scripts;...xtensa-esp-elf\esp-14.2.0_20251107\...;" + $env:PATH
& "...\.espressif\python_env\idf5.5_py3.11_env\Scripts\python.exe" "C:\esp\v5.5.3\esp-idf\tools\idf.py" build
```

### 4.5 组件管理器走的是环境里的代理，不是系统代理

```
ERROR: 'git --git-dir=... fetch origin' failed
fatal: unable to access 'https://github.com/lovyan03/LovyanGFX.git/': CONNECT tunnel failed, response 502
```

环境变量里躺着一个已经失效的 `HTTP_PROXY=127.0.0.1:58408`，而系统代理是 7897。
`git -c http.proxy=...` 单独测能通，cmake 里调用的 git 却仍走 58408。
临时的解法是设 `git config --global http.proxy http://127.0.0.1:7897`，用完记得撤销。

同一个环境还有个坑：工具链版本必须与 IDF 期望一致（这里是 `esp-14.2.0_20251107`），
否则 `check_expected_tool_version` 直接 FATAL。

### 4.6 20 秒的测试片段测不出这个问题

第一版用 20 秒片段对比 10/12/15 fps，结论是「10 fps 就好」——**不完整**。
用户一句「前面几分钟不卡、后面才开始卡」点破了：短片段还没跑完缓冲，
赤字的稳态没暴露出来。改用整段 124 秒之后，三个帧率的差别才完整。

**教训：测吞吐类问题，素材时长必须远超「缓冲量 / 赤字速率」。**

### 4.7 `raw-video` 和卡上的成品对不上，不能盲目重出

打算按 12 fps 全量重建时发现：

```
旧产物（卡上现状）    第001集-鲨鱼舞会.avi
raw-video 源文件      第10集-小鲨鱼.mp4
```

`raw-video` 在出片之后被重新命名过（编号从 `第001集` 变成 `第10集`，标题也不同），
`第10集` 这种不补零的编号按字符串排序会排到 `第2集` 前面，而视频列表就是按名字排的。
**重建前必须核对命名，否则会把用户卡上的标题全换掉。**

---

## 五、可复用的排查顺序

1. **先分清「空间」和「吞吐」**：`heap_caps_get_free_size()` 好看不代表跑得动。
2. 出问题先加计数器，别猜。三个就够：**生产速率**、**消费耗时**、**阻塞时长**。
3. 判定：
   - `blocked≈0` 且速率不足 → 上游供给问题（解码/读卡/demux）；
   - `blocked` 接近调用次数 → 正常背压；
   - 消费耗时尖峰 → UI/SPI/锁。
4. 改素材或改管线之前，先算一遍预算：`1000/fps` 对比实测每帧耗时。
5. 测吞吐问题用**长素材**，短片段只能验证「起点没问题」。
6. 页面/状态类的回归，先看 `pushPage`/`popPage` 有没有调用 `leave()`/`enter()`。
7. 「越播越卡」先查**文件物理布局**：把同一份字节重写到卡上再播一次，
   布局变了而内容没变——这是唯一能单独验证 I/O 的方法（3.11 就是这么定案的）。
8. 帧率**忽高忽低**时，再把素材的逐包码率按时间分桶
   （`ffprobe -show_entries packet=stream_index,pts_time,size`），再和同一时刻的帧率日志对照。
   若帧率跟着码率起伏（而不是单调恶化），问题在「需求撞上限」，不是「越跑越慢」；
   这一条这次直接把「碎片化」的猜测证伪了。
9. 「降帧率就好了」不等于「找到了根因」：帧率、码率、解码量通常是同向变化的，
   要分离它们得换**读源**（RAM 源 vs 卡）或换**物理布局**（连续簇 vs 碎片），而不是换质量参数。

---


## 六、附：原始日志

全部为真机串口原始输出，未删改；括号内是开机毫秒数。取样窗口都取自同一块卡、同一次构建。

### 6.1 启动全量（烧录后首次上电）

```text
I (891) heap_init: At 3FCAE6F8 len 0003B018 (236 KiB): RAM
I (891) heap_init: At 3FCE9710 len 00005724 ( 21 KiB): RAM
I (891) heap_init: At 3FCF0000 len 00008000 ( 32 KiB): DRAM
I (891) heap_init: At 600FE06C len 00001F7C (  7 KiB): RTCRAM
I (905) storybox: PSRAM=8388608 bytes; internal free=277563; largest=114688
I (905) app: app task start: internal=260819 largest=114688 psram=8386088
I (1175) display: PSRAM canvas: ready
I (1175) app: after display: internal=253695 largest=102400 psram=8074784
I (1175) fonts: efontCN: title/body=16px, story=14px, small=12px
I (1175) app: after fonts: internal=253695 largest=102400 psram=8074784
I (1215) ble: BLE service 'StoryBox-CBD6' starting
I (1215) app: after ble: internal=206215 largest=98304 psram=8046268
I (1255) app: after boot screen: internal=206187 largest=98304 psram=8046268
I (1265) fram: legacy FRAM online (8 bank probes passed)
I (1285) app: FRAM ready: brightness=25 rotation=3 eq=0 volume=10 favorites=yes
I (1295) app: parental ready; bind code set=1
I (1295) app: NFC service ready
I (1335) app: SD mount: ok
I (1345) app: boot: before media index: internal=192635 largest=98304 psram=7994600
I (1385) pn532: [NFC] PN532 probe failed: NoDevice (ping=0)
I (1415) pn532: [NFC] I2C scan: 0x0F 0x13 0x17 0x1B 0x1D 0x20 0x22 0x24 0x2F 0x33 0x35 0x38 0x3A 0x3D 0x3F
I (1705) app: media index loaded: 285 tracks, 656 stories
I (1705) app: after media index: internal=192671 largest=98304 psram=7699052
I (1715) app: resume session: 我爱洗澡.mp3 at 109s
I (1715) app: after session restore: internal=191903 largest=98304 psram=7697940
I (1715) power: idle policy: screen off 1 min, deep sleep 1 min (0 = off)
```

### 6.2 视频起播：扫卡、解码器、缓冲池、I²S

```text
I (49451) video: list scan: 208 entries in 295ms
I (51771) video: after decoders: internal=155987 largest=98304
I (51771) video: after pools: internal=155435 largest=98304
I (51771) video: after i2s: internal=131931 largest=86016
I (51771) video: after audio render: internal=131843 largest=86016
I (51771) video: after video render: internal=131615 largest=86016
I (51781) video: after player init: internal=130423 largest=86016
I (51781) video-perf: request=1 stop=9ms setup=10ms run=4ms heap=128823 err=-
I (51781) ESP_PLAYER: Set av_mask: 3
I (51781) ESP_PLAYER: parsed scheme=1 path="/sdcard/video/.fill/伊索寓言/下金蛋的鹅.avi"
I (77216) ESP_PLAYER_PIPELINE: Video decode dst format 0x4c424752
I (77296) ESP_PLAYER_DATA_BUS: Video decode block 153600 x 4 (614400 bytes)
I (77306) ESP_PLAYER_VIDEO_RENDER: Opening: width=320 height=240 fmt=0x4c424752 fps=15
W (52191) SW_MJPEG_DEC: Decode output need 153600
```

### 6.3 15 fps 满帧段（t≈45–52 s，同一段视频的开头）

```text
I (45336) video-ui: draw n=25 avg=20ms max=34ms gap_avg=81ms gap_max=102ms present=46636ms/87097ms
I (45816) video: fb frames=15/s gap_max=81ms copy_max=7836us
I (45836) pcm: write calls=21 blocked=21 avg=69ms max=87ms frames=92610 realtime=100%
I (47346) video-ui: draw n=26 avg=19ms max=31ms gap_avg=76ms gap_max=94ms present=49660ms/87097ms
I (47826) video: fb frames=15/s gap_max=84ms copy_max=12067us
I (47836) pcm: write calls=20 blocked=20 avg=70ms max=89ms frames=88200 realtime=99%
I (49356) video-ui: draw n=24 avg=22ms max=52ms gap_avg=83ms gap_max=120ms present=49167ms/87097ms
I (49836) pcm: write calls=20 blocked=20 avg=70ms max=87ms frames=88200 realtime=99%
I (49886) video: fb frames=15/s gap_max=79ms copy_max=9644us
I (51846) pcm: write calls=20 blocked=20 avg=69ms max=85ms frames=88200 realtime=99%
I (51896) video: fb frames=15/s gap_max=86ms copy_max=13057us
```

### 6.4 衰减进行中（t≈72–76 s）——`blocked` 在窗口内从 8/16 掉到 1/14

```text
I (71866) video-ui: draw n=22 avg=21ms max=42ms gap_avg=93ms gap_max=122ms present=47297ms/87097ms
I (72246) video: fb frames=13/s gap_max=139ms copy_max=7029us
I (72456) pcm: write calls=16 blocked=8 avg=63ms max=87ms frames=70560 realtime=79%
I (73876) video-ui: draw n=20 avg=16ms max=32ms gap_avg=100ms gap_max=146ms present=31927ms/87097ms
I (74356) video: fb frames=11/s gap_max=135ms copy_max=7278us
I (74496) pcm: write calls=14 blocked=1 avg=4ms max=4ms frames=61740 realtime=68%
I (75906) video-ui: draw n=21 avg=17ms max=30ms gap_avg=95ms gap_max=146ms present=32056ms/87097ms
I (76426) video: fb frames=11/s gap_max=137ms copy_max=7069us
```

### 6.5 谷底（t≈114–118 s）

```text
I (114966) video: fb frames=9/s gap_max=155ms copy_max=7019us
I (114996) video-ui: draw n=21 avg=15ms max=31ms gap_avg=102ms gap_max=156ms present=32212ms/87097ms
I (115646) pcm: write calls=13 blocked=0 avg=0ms max=0ms frames=57330 realtime=62%
I (117026) video: fb frames=9/s gap_max=147ms copy_max=6819us
I (117056) video-ui: draw n=19 avg=15ms max=31ms gap_avg=107ms gap_max=158ms present=31810ms/87097ms
I (117796) pcm: write calls=13 blocked=0 avg=0ms max=0ms frames=57330 realtime=60%
```

### 6.6 12 fps 同源整段（t≈16–24 s）

```text
I (16999) video-ui: draw n=25 avg=14ms max=26ms gap_avg=83ms gap_max=94ms present=32586ms/62835ms
I (17279) video: fb frames=12/s gap_max=100ms copy_max=7230us
I (17379) pcm: write calls=21 blocked=21 avg=74ms max=87ms frames=92610 realtime=100%
I (19079) video-ui: draw n=25 avg=13ms max=26ms gap_avg=82ms gap_max=94ms present=41129ms/62835ms
I (19279) video: fb frames=12/s gap_max=92ms copy_max=7902us
I (19469) pcm: write calls=21 blocked=21 avg=73ms max=90ms frames=92610 realtime=100%
I (21359) video: fb frames=12/s gap_max=90ms copy_max=7262us
I (21469) pcm: write calls=20 blocked=20 avg=74ms max=91ms frames=88200 realtime=99%
I (23359) video: fb frames=12/s gap_max=98ms copy_max=7610us
I (23469) pcm: write calls=20 blocked=20 avg=77ms max=96ms frames=88200 realtime=99%
```

### 6.7 10 fps 短片段（t≈16–22 s）

```text
I (16129) video: fb frames=11/s gap_max=108ms copy_max=7262us
I (16239) pcm: write calls=22 blocked=21 avg=76ms max=88ms frames=97020 realtime=105%
I (18069) video-ui: draw n=21 avg=26ms max=31ms gap_avg=99ms gap_max=106ms present=31216ms/66935ms
I (18229) video: fb frames=10/s gap_max=100ms copy_max=7254us
I (18339) pcm: write calls=21 blocked=21 avg=76ms max=85ms frames=92610 realtime=99%
I (20329) video: fb frames=10/s gap_max=100ms copy_max=7175us
I (20439) pcm: write calls=21 blocked=21 avg=75ms max=86ms frames=92610 realtime=100%
```

### 6.8 片段切换瞬间是假阳性，不要当成故障

换片时管线重建，`gap_max` 会出现 1.5–4.4 秒的尖峰，`realtime` 掉到 14%：

```text
I (125659) video: fb frames=9/s gap_max=4361ms copy_max=13122us
I (127649) pcm: write calls=11 blocked=10 avg=72ms max=80ms frames=48510 realtime=14%
I (129739) pcm: write calls=21 blocked=21 avg=64ms max=89ms frames=92610 realtime=100%
```

### 6.9 空闲 60 秒进 deep sleep，USB 直接消失

```text
I (1715) power: idle policy: screen off 1 min, deep sleep 1 min (0 = off)
...
=== port lost: ClearCommError failed (PermissionError(13, '设备不识别此命令。', None, 22)) ===
=== open failed: could not open port 'COM5': PermissionError(13, '拒绝访问。', None, 5) ===
=== watch end (opened 2x) ===
```

### 6.10 非设备侧的现场输出

构建环境（Git Bash 里 `idf.py` 静默不干活）：

```text
$ idf.py build
MSys/Mingw is no longer supported. Please follow the getting started guide ...
$ echo $?
0
```

```python
# idf.py 的真实逻辑：只警告，不调用 main()
if 'MSYSTEM' in os.environ:
    print_warning('MSys/Mingw is no longer supported...')
```

组件管理器走了环境里失效的代理：

```text
CMake Error at .../build.cmake:631 (message):
  ERROR: 'git --git-dir=... fetch origin' failed with exit code 128
  fatal: unable to access 'https://github.com/lovyan03/LovyanGFX.git/':
  CONNECT tunnel failed, response 502
```

单独用 7897 端口测是通的，说明是环境变量里那个 `HTTP_PROXY=127.0.0.1:58408` 已失效：

```text
$ git -c http.proxy=http://127.0.0.1:58408 ls-remote ...
fatal: ... CONNECT tunnel failed, response 502
$ git -c http.proxy=http://127.0.0.1:7897 ls-remote ...
6b09d5c3bec906ad1b4b736ef5bb0060f097cdf9	HEAD
```

工具链版本必须匹配：

```text
CMake Error at .../tool_version_check.cmake:36 (message):
    Tool doesn't match supported version from list ['esp-14.2.0_20251107']
```

默认构建没编 USB 协议，上传工具直接超时：

```text
$ python tools/upload_serial.py COM5 --dir /video a.avi
TimeoutError: 等待响应超时 (id=2)
```

## 七、附：这一轮用到的临时工具

| 工具 | 用途 | 去处 |
|---|---|---|
| `serial_watch.py` | 跨 deep sleep 自动重连的串口抓取 | 临时，未入库 |
| `PcmOutput` 计数器 | `realtime` / `blocked` / `frames` | 诊断版固件，验收后撤 |
| `UiFrameStats` | 单帧绘制耗时与重绘间隔 | 同上 |
| `writeFb` 计数器 | 解码帧到达间隔 | 同上 |
| `tools/build_video_all.ps1` | 按统一帧率重建全部 7 个素材目录（两套变体） | 已入库 |

诊断版计数器目前是**无条件编译**的，每 2 秒三行日志。验收完成后建议用
`#if CONFIG_STORYBOX_VIDEO_DIAG` 包起来留着，排查下一轮同类问题会省很多时间。
