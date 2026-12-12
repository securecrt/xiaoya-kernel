# backport HAL 垫片原型（离线，未部署）

2026-12-11。目标：原厂 turen 算法库原样跑主线，只重写 HAL。

## 已完成
- `mic_array_hal.h`：原厂 ABI（反汇编 libmic_array.default.so
  HMI/open/read_frame 坐实：224B device、close+112、
  read_frame+184、frame 15360B=480x8 int32、ch=8、48k）。
- `hal_shim.c` → `libandroid_hardware.so`：hw_get_module
  ("mic_array") 返回自写 module；device 合并主线两路 PCM
  （PDM 四麦 pcmC0D3c ch0-3、ch4-5 填零、loopback 参考
  pcmC0D4c ch6-7），int32 零缩放，参考按样本计数配对、
  缺参考降级填零不阻塞麦克风。env 可改设备路径；
  XIAOYA_HAL_SYNTH=1 合成帧供离线测试。
- `stubs.c` → libproperty.so / libandroid_cutils.so /
  libtinyalsa.so.1：turenproc 对这三库零符号引用
  （nm -D 实证，唯一 HAL import 是 hw_get_module），
  stub 只满足链接，pcm_* 报 not-ready 不假装成功。
- `build.sh`：aarch64 交叉编译四库 + test 程序
  --no-undefined 链接验证 + turenproc HAL import 解析检查。
  2026-12-11 全过；host 合成帧 ABI 测试 PASS
  （interleave mic0-3,0,0,refL,refR）。
- turenproc 全部 NEEDED：4 垫片 + 7 原厂库 + 系统
  glibc/libstdc++，闭包齐全。

## 唤醒事件不依赖原厂语音服务（证据）
- libturen.so 对 libspeech 零未定义符号（nm -D 实证）；
  speech 只被 turenproc 胶水层引用 4 个符号
  （Speech/SpeechOptions new_instance、Voice/PrepareOptions
  ctor），是云 ASR/TTS 客户端，美国不可用、我们从未用。
- 唤醒判定在 libturen 内（CTC/CRNN + selector），事件经
  30200 socket 发 LocalAwake；处理后 mono 经 BF.out tap
  30003。speechLoaded 只门控 VCS 一级（NOTES pass 6），
  不门控唤醒事件生成。
- 方案：保留原厂 libspeech.so 在依赖闭包里满足链接，
  但永不 prepare/configure/连接；唤醒与 BF.out 照常。
  不写 speech stub 冒充 ready——PrepareOptions 含 6 个
  std::string，伪造对象布局风险大于收益。
- 待真机验证（部署后）：不连 speech 时 30200 是否照常
  发 LocalAwake。若被丢，再逆 turenproc 胶水层门控点。

## 未做（等拍板部署）
- 未拷库进 NFS rootfs、未改音箱任何环境/服务。
- 参考固定偏移（PDM 群延迟 vs loopback）未标定，
  部署后用 AEC ERLE 扫偏移定。
- turenproc 与 xiaoya-frontend 独占麦克风冲突：
  部署时停 frontend 或改吃 BF.out。
