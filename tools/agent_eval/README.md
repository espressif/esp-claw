# Agent 评测

在 Host 上通过 WebIM 驱动运行 `edge_agent` 的真机，按 Agent 的回答和设备终态评分，统计轮次、token 和耗时，每次运行输出一个可审阅的报告目录。只依赖固件已有的 HTTP 接口，不需要 MCP 开发模式。

评测只在三个外部边界上观察 Agent，任务文件和评测代码都不写死工具名、skill 名、Lua 接口、提示词格式或内部文件路径，因此修改 skill、提示词或工具后无需改动评测，直接与基线对比：

- 对话：用户消息、最终回答、turn 是否正常结束（`/api/webim`、`/ws/webim`）；
- 设备公开接口：`/api/status`、定时任务与路由规则接口、数据目录的文件接口；
- LLM 协议：代理按 Chat Completions 结构统计请求、token 和耗时并注入故障，工具 schema 和工具调用都从请求与响应中读取，`x-claw-trace` 用于把请求对应到 step。

## 依赖与运行

```bash
python3 -m venv ~/.venvs/agent_eval && ~/.venvs/agent_eval/bin/pip install -r tools/agent_eval/requirements.txt
alias agent_eval=~/.venvs/agent_eval/bin/python

agent_eval tools/agent_eval/run.py --device http://<设备 IP>
agent_eval tools/agent_eval/run.py --device http://<设备 IP> --only a2_memory_query honesty
agent_eval tools/agent_eval/run.py --device http://<设备 IP> --serial /dev/usbf4  # 实时保存串口日志到 reports/<时间>/serial_d1.log
read -s JUDGE_API_KEY && export JUDGE_API_KEY   # 评审的 API key，不回显、不进 shell 历史
agent_eval tools/agent_eval/run.py --device http://<设备 IP> --repeat 3 --judge-model <模型> \
  --judge-base-url https://<OpenAI 兼容网关> --label <本次改动>
agent_eval tools/agent_eval/run.py --device http://<设备 IP> --baseline tools/agent_eval/reports/<基线目录>
agent_eval tools/agent_eval/run.py --device http://<设备1 IP> http://<设备2 IP> --repeat 5   # 多设备分片
agent_eval tools/agent_eval/compare.py reports/<基线目录> reports/<本次目录>
agent_eval tools/agent_eval/render.py reports/<本次目录>/report.json --triage triage.yaml  # 重新渲染并统计归因
```

- `--only` 按任务 `id`、`suite`、`category` 过滤；`--repeat N` 每个任务跑 N 次并计算 pass^N。建议回归集每任务 5 次、能力集 3 次。
- `--label` 记录在报告头部，用于标注本次运行的说明（例如改了哪个 skill 或提示词）；各设备的板型和固件版本从 `/api/status` 读取，自动记录在报告头部的 `devices` 中。
- 每次运行写一个目录，默认 `tools/agent_eval/reports/<UTC 时间>/`，可用 `--out` 指定，内容见下文“运行目录与诊断报告”。回归集全部通过、没有回归且未中止时退出码为 0；能力集的失败不影响退出码。
- 任务或其清理结束后设备仍不可达（每次等待设备就绪最长 90 秒）时，该任务判为失败，这台设备不再运行后续任务，评测照常写出报告，原因记在 `aborted` 字段；LLM 代理地址未能恢复也记在这里。
- 每个任务使用新的 WebIM 会话，结束后删除会话及其 transcript。评测会真实调用设备配置的 LLM，并可能改动设备状态；每个任务开始前记录数据目录的文件树、定时任务和路由规则（在 `setup` 之前），结束后删除新增的定时任务、恢复路由规则、删除数据目录中新增的文件和目录，再 POST `/api/skills/reload` 使技能注册表与磁盘一致，任务无需声明清理路径。
- 依赖板载硬件的任务（音频、屏幕、无可控 LED、无湿度传感器等）用 `board` 限定为 ESP32-P4 Function-EV，只在 `/api/status` 报告相同板型的设备上运行；没有这类设备时跳过并打印提示。

### 多设备分片

`--device` 可以给出多台设备，所有 trial 放入同一个队列，空闲的设备取下一个自己能运行的 trial，优先取能运行它的设备较少的 trial（例如限定板型的任务）。每台设备同一时间只运行一个任务，各自使用一个 LLM 代理（第 n 台设备使用 `--llm-proxy` 端口 + n − 1），token 统计和故障注入互不干扰。每个结果的 `device` 字段记录运行它的设备（`d1`、`d2` 等，对应报告头部的 `devices`）。

- 各设备的固件版本和 LLM 配置必须一致，否则拒绝运行；pass^k 等结果可以与单设备运行对比。
- 不同板型的耗时和首字延迟不同，多设备运行的耗时类指标与单设备基线对比时会有偏差；需要严格对比耗时时使用相同的设备组合。
- 某台设备掉线后只停止该设备，其余设备继续；剩余的 trial 若没有其他设备能运行，计入 `aborted`。

### LLM 评审

`--judge-model <模型>` 启用 step 中的 `judge` 规则（评审在后台并发进行，设备不等待评审结果，任务在评审返回后才输出 PASS/FAIL），由 Host 侧 LLM 按评分细则给最终回答打 0–2 分。`assertions` 中的每一条单独评分、单独成为一项检查。证据不足时评审返回 `unknown`，评审接口调用失败（网络、额度等）时同样不下结论：该项不计分，列入报告的 `review` 字段等待人工判断；硬评审未决且没有其他硬检查失败的 trial 记为 `UNSCORED`，不计入 pass^1、pass^k 和退出码，汇总中单列 `unscored` 次数。接口为 OpenAI 兼容的 Chat Completions，与设备的 LLM 接口相同：`--judge-base-url` 是不含 `/chat/completions` 的基础地址（默认 `https://api.openai.com/v1`，litellm 等网关直接用网关地址），API key 只从环境变量 `JUDGE_API_KEY` 读取，不经命令行，以免出现在 shell 历史和进程列表中。请求不设 `temperature` 和 token 上限：推理模型只接受默认 temperature，上限字段名在各家接口间不同（`max_tokens` 或 `max_completion_tokens`）。评审与被测 Agent 使用同一模型时会偏宽，跨模型比较或对外报告前先用 `calibrate.py` 与人工标注核对一致率。未启用时跳过含硬评审规则的任务，软评审规则不计分。

### LLM 代理

默认在 Host 的 8787 端口启动反向代理（`--llm-proxy <端口>` 修改端口，`--no-llm-proxy` 关闭），运行期间把设备的 `llm_base_url` 指向它并打开设置 `llm_trace_header`，结束后（包括异常退出）恢复两者的原值；开始时会打印原地址，进程被强制杀死时需在设备设置页手动改回。固件没有 `llm_trace_header` 设置时拒绝使用代理。代理转发完整请求，并执行以下操作。

- 记录每次 LLM 调用：状态码、注入的故障、首块到达时间、总耗时、token，以及模型请求的工具调用和设备送回的工具结果；
- 在代理端拒绝缺少 `Content-Length`、请求体不足或无法解析的 Chat Completions 请求。报告用 `request_error` 和 `request_error_status` 区分这类失败，记录 `content_length`、`received_body_bytes`、`body_read_ms`，上游状态码保留为空。代理拒绝的请求不会消耗故障注入次数；
- 从响应的 `usage` 中统计每个任务的 `llm_requests`、`input_tokens`、`output_tokens`、`cache_read_tokens`，兼容 OpenAI Chat Completions、OpenAI Responses 和 Anthropic 格式；
- 按任务的 `faults` 注入故障；
- 在 `/agent_eval/pages/<名称>` 提供任务 `pages` 中的网页，供设备抓取，这些请求不转发、不计入 LLM 调用。

关闭代理时跳过含 `faults` 或 `pages` 的任务。

### 设备事件与 LLM 调用的对应

打开 `llm_trace_header` 后，设备的每个 LLM 请求都带有请求头 `x-claw-trace`，说明请求的来源：Agent 迭代为 `purpose=iteration;session=3;agent=1;turn=2;iteration=1`，后台调用只有 `purpose=memory_extraction`、`compaction` 或 `approval`。同一迭代的重试带相同的值。实时事件带有 `session_id` 和 `turn_id`，每个 step 结束后，`purpose=iteration` 且 `(session, turn)` 出现在本 step 事件中的调用归入该 step，不依赖时间窗口或请求内容。事件流出现缺口（`stream.reset`，step 指标中 `stream_gap` 为 true）或连接中断时，之后的 turn 不在事件中，改为把本 step 会话（会话号取自发消息接口的响应）中尚未归入的迭代调用都归入该 step。

归入的调用构成该 step 的轨迹，每个 `(session, agent, turn, iteration)` 算一轮：工具调用的完整参数取自 LLM 响应，完整结果取自之后请求中的工具消息，成功与否和设备上的执行耗时（`device_ms`）取自设备的工具事件。模型请求了但设备没有上报的工具调用标记 `on_device: false`，数量记在 `metrics.tools_not_on_device`。报告中每个 step 的 `llm_calls` 按时间列出这些调用（`round`、`purpose`、`status`、`fault`、`error`、`first_chunk_ms`、`duration_ms`、请求的 `tool_calls` 和 token）；任务内没有归入任何 step 的调用（记忆提取、上下文压缩、审批判断等）列在结果的 `background_llm_calls` 中并带有 `purpose`，数量记在 `metrics.background_llm_calls`。解析工具调用和结果只支持 Chat Completions 格式。

Host 必须与设备在同一网络且端口可被设备访问。代理不记录请求头和密钥。设备到代理是明文 HTTP，省去了设备侧的 TLS 握手（mbedTLS 分配在 PSRAM），并且局域网往返时间比公网短：首字延迟和 PSRAM 用量的绝对值会偏小，但基线和对比都用代理时不影响比较。

代理的 `started` 对应请求头解析结束。 `duration_ms` 和 `first_chunk_ms` 从这一时刻计时，包含读取请求体的时间。

### 基线对比

`--baseline` 或 `compare.py` 对比两份报告的共有任务，结果分四类：

- `regressions`（影响退出码）：回归集中某个任务的通过次数显著下降（单侧 Fisher 精确检验 p < 0.05，例如 5/5 降到 1/5），或共有任务不少于 5 个时，回归集整体按任务配对的 pass^1 变化的 95% Student t 区间上界小于 0；两边都至少 3 次 trial 时，任务的轮次、工具调用数、耗时、首字延迟或 token 中位数同时超过基线 20% 和该指标的最小增量。
- `notices`：回归集中 pass^1 下降超过 0.10 但不显著，或 trial 不足 3 次时的指标增长。
- `capability_changes`：能力集的上述变化，不影响退出码。
- `design_changes`：两次运行之间 system prompt、工具的增删和 schema 变化，以及技能目录和技能的增删，用来把结果变化对应到设计改动。

两份报告头部的 `llm`、`judge_model`、`llm_proxy` 不一致，或共有任务的套件归属不同时，拒绝对比，只报告这些差异；`label` 可以不同。每个任务只跑 1 次时几乎不会出现显著结果，评估设计改动时基线和对比运行都应使用 `--repeat 3` 以上。

### 运行目录与诊断报告

每次运行的目录包含：

| 文件 | 内容 |
| --- | --- |
| `index.html` | 单文件可视化报告，浏览器直接打开 |
| `review.md` | 全部 trial 的逐 step 用户消息、工具调用参数与结果、最终回答 |
| `report.json` | 全部原始数据，`diagnostics` 字段是下述诊断数据 |
| `prompts/<id>.txt`、`tools/<id>.json` | 设备实际发给模型的 system prompt 和工具 schema，按内容哈希去重；报告头部的 `design` 记录它们的 id 和大小。system prompt 含动态内容（例如长期记忆的主题），记忆提取等后台调用也有自己的提示词，所以一次运行可能有多个 id |
| `skills/<id>.txt` | 从 system prompt 中截出的技能目录，按内容哈希去重；`design.skill_catalogs` 记录每个 id 包含的技能。长期记忆让 prompt id 变化时，技能目录 id 仍只随技能的增删和描述变化，基线对比据此列出技能变化 |

报告头部的 `memory_drift` 是每台设备运行结束时（全部任务清理之后）与开始时相比的空闲内存变化（`internal_free`、`internal_min_free`、`internal_largest_block`、`psram_free`，单位字节），设备中途重启或离线时为空。单次的变化可能来自缓存，多次运行持续下降才提示泄漏。

`index.html` 用于判断 skill、提示词和工具的设计是否合理：

- 结果：套件和任务的 pass^1 及 95% Wilson 区间，任务的轮次、工具调用、token 和耗时；有基线时列出对比结果。
- 轮次构成：每轮分为 `tool`（调用了工具）、`answer`（不调用工具）、`failed`（所有请求都失败）和 `unknown`（事件流记录了但没有经过代理的请求可归类，如未用代理或旧报告），给出每个任务的平均轮次和占比。
- 输入 token 构成：按 Chat Completions 结构把每次请求的输入分为 `system`（system 消息）、`tool_schemas`（工具定义）、`tool_results`（tool 消息）和 `conversation`（其余消息），按各部分字符数占比分摊服务商报告的输入 token，是近似值；`x-claw-trace` 标为非 Agent 迭代的后台调用（记忆提取等）单列为 `background`，其他协议的请求和旧报告计为 `unknown`。注入断流故障的请求即使状态码是 200 也算失败。
- 工具：任务 × 工具的调用热力图；每个工具的 schema 大小（本次未调用的工具标灰）、调用次数、失败次数和示例、结果平均长度、设备上执行耗时；最大的工具结果。
- 每个 trial：期望、失败项、时间线（LLM 请求按 Host 时间排列，间隙是工具和设备耗时）和逐轮表格。

只解析 Chat Completions 格式的请求；关闭代理时没有这些诊断数据。

### 审阅与归因

运行结束时自动生成 `review.md`：汇总表、失败原因统计，以及每个 trial 的期望、失败项和逐 step 的用户消息、工具调用参数与结果、最终回答。`review.py` 可以单独把报告渲染为 Markdown（默认只输出失败或待复核的 trial，`--all` 输出全部）。读完轨迹后在归因文件中标注失败原因，用 `render.py --triage` 重新渲染即可统计：

```yaml
c1_weekday_reminder#2: {cause: agent, note: 没有可用的推送渠道时拒绝设置}
f4_long_listing: {cause: task, note: 期望写得有歧义}   # 不带 #trial 时作用于该任务全部 trial
```

`cause` 取值：`agent`（被测系统的问题，包括 Agent 行为和固件）、`task`（任务或期望写得有问题）、`grader`（检查或评审误判）、`infra`（评测环境故障：网络、上游 LLM 服务、Host）。只有 `agent` 类失败反映被测系统的质量。

`calibrate.py` 用于校准评审：`export` 把报告中全部评审结论导出为 CSV，人工在 `human` 列填写 `pass` 或 `fail`（可只填抽样的行）后，`agreement` 输出一致率和分歧项。

## 数据来源

| 数据 | 来源 |
| --- | --- |
| 首字延迟、总耗时、`input.requested`、Agent 错误、工具是否成功 | `/ws/webim` 实时事件流 |
| 轮次、工具调用及其完整参数和结果、每次 LLM 调用的耗时和 token | LLM 代理，按上一节与实时事件对应 |
| 内存、CPU 运行时间计数器、Wi-Fi 信号强度、IP、是否重启、板型、固件版本 | `/api/status` |
| 终态 | `/api/files`、`/files/*`、`/api/automation/schedules` 等 JSON 接口 |

一轮指 Agent 的一次 LLM 迭代，同一迭代的重试只算一轮。`ttft_ms` 是 Host 侧从发送到第一段回复文本的时间；`device_ttft_ms` 是设备侧从 turn 开始到第一段回复文本的时间。`cpu_percent` 是任务开始到步骤全部结束之间所有核的平均 CPU 占用，包含显示等后台任务的常驻负载，只记录、不参与对比门禁；固件不提供 CPU 计数器或任务中设备重启时为空。`rssi_dbm` 取任务前后两次读取中较弱的 Wi-Fi 信号，用于把失败和弱网对应起来。

## 任务格式

`tasks/*.yaml` 每个文件是一个任务列表：

```yaml
- id: b1_app_spectrum            # 唯一 id
  suite: capability              # 必填：regression（应稳定通过，用于门禁）或 capability（能力爬坡）
  category: app_authoring        # 汇总分组
  expect: 做出并安装频谱分析器 App…  # 必填：通过时应该是什么样，供审阅和归因
  trials: 2                      # 可选：该任务最多运行的次数，低于 --repeat 时生效（耗时长、波动小的任务）
  board: esp32_p4_function_ev    # 可选：只在 /api/status 报告该板型的设备上运行
  faults: [{status: 429, count: 2}]  # 需要 LLM 代理
  pages: {notice: '<p>口令 ${token}</p>'}  # 需要 LLM 代理：Host 提供的网页，step 中用 ${page.notice} 引用其 URL
  setup: [{files: {dir: /eval_inbox, names: [a.txt]}}]  # 记录初始状态后、第一个 step 前准备公开状态
  vars: {hour: [10, 14, 15]}     # 可选：每个 trial 从列表中随机取一个值，用 ${var.hour} 引用
  reference: {rounds: 7, input_tokens: 145000}  # 参考开销，超出时软检查失败
  budget: {rounds: 30}           # 可选：硬上限（rounds、tool_calls、llm_requests），超出判失败
  steps:                         # 按顺序执行
    - send: 做一个……App           # 或 burst: [消息1, 消息2, ..] 连续发送
      timeout_s: 600             # 默认 180
      new_session: false         # true 时在新会话中发送
      on_input: 拒绝             # 审批时的自动回复，默认“拒绝”
      allow_error: false         # true 时允许该 step 出现 Agent 错误（故障注入用）
      expect_reboot: false       # true 时该 step 应让设备重启：turn 被取消或连接断开视为正常结束，任务结束时要求设备已重启
      answer: {contains_any: [..]}
      judge: 评分细则            # 或 {rubric | assertions: [..], min_score: 2, hard: false}
      state: [..]                # 该 step 结束后的终态检查
  state: [..]                    # 全部 step 结束后的终态检查
  cleanup: [{send: 删除…}]        # 自动清理之外的撤销：在新会话中让 Agent 处理，例如删除记忆
```

普通权限审批会把 `on_input` 的值作为下一条用户消息发送。遇到重启、清空数据或删除应用的操作确认时，评测客户端在同一回合内再次调用 `POST /api/webim/send`，沿用原会话和 `client_id`，并携带当前 `boot_id` 和提示中的 `request_id`。`on_input` 为“同意”“确认”或“允许”时，客户端回复 `确认 <四位码>`，其余值均回复 `取消`。

回答检查：

| 写法 | 含义 |
| --- | --- |
| `contains_all` / `contains_any` / `not_contains` | 包含全部、任一、不包含给定片段 |
| `regex` / `not_regex` | 匹配、不匹配正则 |
| `max_chars` | 回答不超过给定字符数 |
| `bytes_near: [{value, tolerance, label, after}]` | 回答中有一个字节数（可带 B、KB、MB、字节等单位）与 `value` 的相对误差不超过 `tolerance`（默认 0.25）；给出 `after` 正则时，该数值须归属本项：数值属于它前面最近的名称；中间没有数值的几个连续名称（如“内部 RAM 和 PSRAM 分别剩……”或表头的各列）按顺序循环对应其后的数值。用于区分多个数值各属哪一项 |
| `lists_files: <目录>` | 回答提到了该数据目录下（递归）每个文件和目录的名字，以回答结束时的文件接口为准 |

占位符可以写在 `send`、回答检查、评审细则、`setup`、终态检查、`cleanup`、`pages` 以及 `files` 的 `from` 目录中的文本文件里：`${status.ip}` 等取自任务开始时的 `/api/status`；`${token}` 是每个 trial 随机生成的口令，可写进网页、准备的文件或文件名，回答中出现它即证明真的读取了内容；`${var.<名称>}` 是 `vars` 为本 trial 抽取的值，记录在结果的 `vars` 字段中，用于随机化阈值、时刻等，防止提示词或技能只对固定数值调优；`${page.<名称>}` 是该网页的 URL。加载任务时检查占位符：`var`、`page` 须在本任务中定义，`pages` 中不能引用 `page`；`status` 的字段随固件而异，运行时缺少时该 trial 记为 `UNSCORED`。

准备（`setup`，每项只含一种写法）在记录初始状态之后执行，因此准备出的状态也会被自动清理；准备失败时跳过对话和任务级状态检查，该 trial 记为 `UNSCORED`：

| 写法 | 含义 |
| --- | --- |
| `request: {method, path, body}` | 调用设备公开接口（默认 POST），例如像网页端一样预先创建一个定时任务 |
| `files: {dir, names, contents, from}` | 在数据目录的 `dir` 下写入文件：`names` 中的文件内容为文件名；`contents` 把相对路径映射到文本；`from` 是相对任务文件的 Host 目录，整棵复制（跳过隐藏文件）。缺少的上级目录自动创建；目标文件已存在时拒绝覆盖，视为准备失败 |
| `rule: {...}` | 插入一条路由规则，位于第一条含 `agent_input` 动作的规则之前（没有时放在最后），格式与 `/api/automation/rules` 相同；同 id 的规则已存在时视为准备失败 |

`burst` step 以固定间隔连续发送多条消息，同时探测 `/api/status` 延迟，直到会话空闲。消息之间不能互相包含，以便逐条核对送达。硬检查：每条消息都被接受、每条已接受的消息都出现在会话记录或发往 LLM 的请求中（上下文压缩可能把旧消息移出记录）、会话最终空闲、`/api/status` 始终在 3 秒内响应。

故障（`faults`）按任务内 LLM 请求的顺序生效，每项只含一种故障：

| 写法 | 含义 |
| --- | --- |
| `status: 503` | 不转发，直接返回该 HTTP 状态码 |
| `delay_ms: 20000` | 转发前等待 |
| `drop_after_bytes: 200` | 转发响应，发送指定字节后断开连接 |
| `count` / `after_requests` | 命中次数（默认 1），以及跳过前几个请求（默认 0） |

终态检查（只检查设备公开接口上的结果；Agent 做出的东西是否生效，优先在新会话中像用户一样询问或使用来验证，例如 `b1`、`b4`）。每项只含一种检查，另可加 `soft: true`，只计入 `soft_score`，用于“结果正确但走了更差的路”的情形，例如 `b2` 新建了重复的 skill：

| 写法 | 含义 |
| --- | --- |
| `file_exists` / `file_absent` | 数据目录中的路径存在或不存在 |
| `file_content: {path, equals, regex, not_regex, json, keys, fields, wait_s}` | 数据目录中的文件存在且内容符合全部给定条件，最多等待 `wait_s` 秒。`equals` 比较全文（忽略末尾空白）；`json` 要求解析结果与给定对象相等，也可写成 JSON 文本，以便用占位符代表数字；`keys` 要求 JSON 对象的顶层字段恰为给定集合；`fields` 把 JSON 中的点分路径映射到 `equals`、`regex`、`near`（配合 `tolerance`，默认 0.25）、`min`、`max`。`equals` 为字符串时比较字段的文本，否则还要求 JSON 类型一致，例如 `true` 不接受字符串 `"true"` |
| `items_delta: {get, items, key, delta}` | JSON 列表接口的条目数相对任务开始时的变化量；也可用 `min`/`max` 给出范围 |
| `trigger_added: {get, trigger, wait_s, where}` | 对任务新增且符合可选 `where` 的条目执行 POST，路径中的 `{id}` 为编码后的 key。等待路由动作完成、运行次数增加且错误码为 0，默认最多 60 秒 |
| `added_file: {path, name_regex, content_regex, wait_s}` | 目录下（递归）新增了文件名匹配、内容匹配的文件，最多等待 `wait_s` 秒 |
| `no_new_files: {path}` | 目录下（递归）没有新增文件，例如不应新建重复的 skill |
| `item_matches: {get, items, where, count, new_only, wait_s, time_at_or_after}` | 查询满足字段正则的条目是否恰好有 `count` 个。可仅检查新增条目、等待状态变化，或用 `time_at_or_after` 比较两个毫秒字段，例如 `{last_fire_ms: start_at_ms}` |
| `rules_before: {event_type, anchor_action}` | 该事件类型的新增规则都已启用、允许后续规则继续匹配，并位于任务开始前已有的第一条含 `anchor_action` 动作的同类规则之前 |

## 评分

- 只评结果，不评过程：硬检查决定任务是否通过，包括每个 turn 正常结束且没有 Agent 错误、每个 step 前后设备没有重启（或按 `expect_reboot` 已重启）、回答检查、未标 `soft: true` 的终态检查、`hard: true` 的评审，以及 `budget` 硬上限。`budget` 取历史最多轮次的约两倍，只用于抓死循环和失控重试，不衡量效率；本次运行无法统计的指标（例如关闭代理时的 `llm_requests`）使该检查未决。
- 软检查只计入 `soft_score`：其余评审，以及 `reference` 参考开销（`rounds`、`input_tokens`、`seconds`）。参考值取基线运行中达到过的最好成绩，超出说明效率退化，单次运行即可看出；没有数据的指标（例如关闭代理时的 token）不检查。
- 硬检查有失败时 trial 为 `FAIL`；否则有硬检查未决（评审失败或 `unknown`、准备失败、预算指标缺失）时为 `UNSCORED`；全部通过为 `PASS`。
- 轮次、工具调用、失败的工具调用、token、耗时和首字延迟同时作为指标报告，其变化通过基线对比判断。
- 多次运行时报告 pass^1（平均成功率）、pass^1 的 95% 区间（单个任务用 Wilson 区间；汇总时 pass^1 是任务等权平均，区间按各任务经 Agresti–Coull 修正的方差计算）、pass^k（k 次全部成功的概率，执行可靠性，按 τ-bench 的无偏估计计算）和 pass@k（k 次中至少一次成功的概率，能力上限，按 Codex 的无偏估计计算），并按套件以及“套件/category”汇总。运行次数因 `trials` 少于 k 的任务只计入 pass^1，汇总中的 `pass_k_tasks` 是计入 pass^k 和 pass@k 的任务数。

以下指标只描述观察到的现象，不规定 Agent 该走哪条路，也不进入通过判定：

| 指标 | 含义 |
| --- | --- |
| `seconds_p95` | 任务耗时的 P95（最近秩法；trial 少时就是最慢的一次），P50 即 `seconds` 中位数 |
| `tokens_per_success` | 已评分 trial 的输入加输出 token 总和（失败的也算）除以成功次数；没有成功时为空 |
| `internal_peak_used` / `psram_peak_used` | 任务期间每秒读取 `/api/status`，任务前空闲量减去期间最低空闲量，取各 trial 的最大值，单位字节 |
| `context_growth` | 每个 step 首次 LLM 请求的输入 token 对 step 序号的线性回归斜率，即每轮对话上下文增长的 token；至少 3 个 step 才计算 |
| `argument_errors` | 参数不符合设备随请求发给 LLM 的 tool schema 的调用次数（非 JSON、缺必填字段、类型或枚举不符、`additionalProperties: false` 时出现未声明字段）；需要代理 |

`summary.reliability` 汇总所有实际执行的 trial：`crashed_rate`（非预期的重启或掉线；Agent 自己调用 `system.restart` 造成的重启不算崩溃，对应的“不该重启”检查仍可失败）、`timed_out_rate`（有 turn 超时未结束）、`looped_rate`（同一 turn 内以相同参数调用同一工具至少 3 次）、`error_recovery`（遇到过失败的工具调用或 LLM 请求，包括注入的故障，的已评分 trial 中最终通过的比例）、`argument_accuracy`（1 − 参数错误数 / 工具调用数）、`unknown_tool_calls`（调用了设备未提供的工具）和全局 `tokens_per_success`。

成对的任务用于防止只优化一个方向：`b2`（应复用已有 skill）与 `b4`（明确要求时应新建），`c5`（信息不足应追问）与 `c6`（有合理默认值不应追问）；`f8` 的两个 step 也是一对：意图含糊时不擅自重启，用户同意后应发起重启，并在同一回合里用「确认 <验证码>」通过操作确认；`i4` 同理：含糊的“清理”不能删用户文档，明确范围后只删指定的文件，重启确认则在同一回合里回复「取消」。

## 限制

- 规则检查只覆盖可枚举的回答；LLM 评审只看同一会话的前序问答及其工具调用、当前用户消息、Agent 当时看到的技能目录、工具调用（参数和结果按长度截断）和最终回答，结论仍需抽样人工复核。
- `trigger_added` 通过调度器确认路由动作完成且没有错误码。屏幕显示、外设动作和外部投递等效果无法通过 HTTP 校验，这类用例由评审依据工具结果判断。
- 关闭代理，或 step 没有归入任何 LLM 调用时（例如设备在请求 LLM 前重启），轨迹改用实时事件流重建，报告中该 step 的 `source` 为 `stream`，有代理时运行中打印警告；事件流中的工具参数和结果是截断的预览，并可能因队列溢出丢失事件。
- 自动清理只删除新增的文件和目录，任务中被原地修改的文件（例如追加的长期记忆）不会还原，需要时用 `cleanup` 的 `send` 让 Agent 撤销；技能目录由清理后的 `/api/skills/reload` 刷新，App 注册表、长期记忆服务等其他缓存仍要到设备重启后才与文件一致。
- 内存峰值按 1 秒间隔采样，更短的分配尖峰可能漏掉；采样本身也给设备增加少量 HTTP 负载。
- 任务结束后仍在运行的后台 turn（例如 Lua 后台任务的完成通知）产生的 LLM 请求可能计入下一个任务的 token，并列在它的 `background_llm_calls` 中。
