# 配置字段完整参考

xiaoya-ai 配置文件：主线 `/etc/xiaoya/config.json`，原厂默认
`/data/xiaoya/config.json`（DefaultConfigPath）。结构定义
`~/workspace/xiaoya/internal/config/config.go`，本文与之同步。
不含任何真实密钥；`gemini.api_key` 只存在音箱 config，禁止进文档/仓库/日志。

注意：网页保存 config 时后端保留部署字段
frontend/wake_socket/mixer_control/echo_gate/preroll_seed_ms
（2026-12-11 修复，此前保存会把 frontend 写回 turen）。
frontend/mixer_control 启动时读一次，改后需重启 ai-service。

## gemini
| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| api_key | string | 空 | Gemini key，唯一来源；勿外泄，考虑轮换 |
| api_base_url | string | wss://generativelanguage.googleapis.com | Live API 地址 |
| proxy_url | string | 空 | 代理 |
| model | string | gemini-3.8-live | Live 模型（当前部署 gemini-4-live） |
| voice | string | Aoede | 音色，名单 API 拉取+缓存 |
| system_prompt | string | 小雅管家预设 | 人设提示词 |
| preset_id | string | xiaoya | 预设 id |
| google_search | bool | false | Live 搜索 grounding（付费层） |
| thinking_level | string | low | 思考等级 |
| session_idle_timeout_sec | int | 120 | 空闲超时，钳 15–3600（方向约 45 待定） |
| resume_ttl_minutes | int | 10 | 上下文保留时间（分钟），网页 Gemini 配置可改；0=不保留上下文，钳 0–120，未配置默认 10 |
| agent_mode | string | delegate | delegate=后台决策 / direct=Live 直连工具 |
| agent_model | string | gemini-3-flash-preview | 后台决策模型 |
| agent_fallback_models | []string | 空 | 回退模型链，空=内置默认链 |
| search_cooldown_sec | int | 300 | 搜索熔断冷却 |
| search_url | string | 空 | SearXNG 地址（多源查询） |

## audio
| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| frontend | string | turen | turen=原厂 / wake=主线 xiaoya-frontend socket；主线部署 wake |
| wake_socket | string | /run/xiaoya-audio.sock | wake daemon socket |
| mixer_control | string | Master | 主线须 AD82584F Master |
| echo_gate | bool | false | 播放时送静音给 Gemini（半双工）；主线部署 true |
| preroll_seed_ms | int | 800 | 手动启动 preroll 种子；唤醒启动全丢 preroll 不用此值，钳 0–1000 |
| volume | int | 170 | 原厂标尺 120–220，0=静音；后端 clamp 0–220 |
| chime_enabled | bool | true | 提示音 |
| greeting_enabled | bool | true | 开机问候（部署关） |
| greeting_text | string | Hi，我是小雅 | 问候文本 |
| wake_ack_enabled | bool | true | 本地原厂 awake 应答（setupComplete 后播，替代滴声）；部署 false=滴声 |
| wake_ack_text | string | 我在 | 应答标签，仅原厂素材 |
| alarm_sound | string | 原厂闹钟路径 | 闹钟声音 |

唤醒逻辑定版：唤醒事件前音频全部丢弃，只送滴声/就绪后 live 音频；
Gemini 不说「我在」；连接失败播原厂失败语音+红灯。

## led
| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| brightness | int | 180 | 钳 0–255 |
| idle_glow | bool | true | 待机微光 |
| idle_color / listening_color / thinking_color / speaking_color | string | #ffffff/#00ff00/#2078ff/#2078ff | 主线 36 路单色 ring 按亮度渲染，颜色通道顺序未验 |
| night_mode_enabled | bool | false | 夜间模式 |
| night_start / night_end | string | 23:00 / 07:00 | 夜间时段 |
| night_brightness | int | 0 | 夜间亮度 |

## wake_word / music
| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| wake_word.enabled | bool | true | 唤醒事件是否启动对话 |
| music.url | string | 空 | sodam-svc 地址，部署 http://10.0.0.20:8377 |

## 其他配置文件
- initramfs `etc/nfs.conf`：NFS_SERVER/NFS_EXPORT/NFS_MOUNT/NFS_ROOTFS（BUILD.md §5）
- `wifi-creds.conf`（台式机，600，gitignore）：Wi-Fi 凭据，构建注入，勿打印
- xiaoya-frontend 参数：--stats-sec/--socket/--mww-gain-db（mww 固定 feed 增益，默认 24；BfOut 增益为唤醒一次性归一化，无参数）/--no-aec/
  --ref-gain-db/--aec-gain-db/--ref-delay-ms/--aec-dump（BUILD.md §6）
