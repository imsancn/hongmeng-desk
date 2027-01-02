# OHDesk 文件互传开发设计

**状态**　待评审，尚未接入应用。目标平台为 KaihongOS 6.1 PC（API 23、x86_64）。用[双端联动](design/previews/file-pair.html#files)走完一次文件往返，或用[场景演练](design/previews/file-transfer.html)检查单个操作和故障恢复。两个页面都只使用内置样本。

**直接复制粘贴**　[远控桌面](design/previews/file-transfer.html#desktop)和[文件窗口](design/previews/file-transfer.html#client)都支持快捷键演示。选中文件按 Ctrl+C，切到目标位置按 Ctrl+V。具体授权、剪贴板协议和兼容性见[文件复制粘贴设计](file-clipboard.md)。

## 1. 首版建议

在「远程协助」的连接表单和「共享本机」的邀请表单增加「远程桌面 / 文件互传」用途，默认仍选桌面。桌面会话经双方单独授权后，可直接在两端文件管理器之间复制粘贴，无需退出远控。文件窗口采用独立登录，主控可以用复制粘贴或发送、下载按钮传输单个普通文件。机主决定公开哪些文件、是否接受每次写入。文件窗口内复制只使用会话内的文件引用，既不采屏也不读写系统剪贴板。

| 发起端（主控） | 接入端（机主） | 发起端能做什么 | 首轮验证通道 |
| --- | --- | --- | --- |
| OHDesk | Windows 原版 RustDesk 1.5.5 | 浏览对方允许访问的目录，向当前目录上传，从中下载 | 自建 hbbs / hbbr |
| Windows 原版 RustDesk 1.5.5 | OHDesk | 使用原版「文件传输」入口，取走机主选中的文件，向虚拟目录上传 | 自建 hbbs / hbbr |
| OHDesk | OHDesk | 两端分别使用上述主控、机主流程 | 公钥直连、自建中继 |

这是独立文件窗口的目标矩阵，需逐格实测。**文件窗口里的任务均由主控发起，文件双向流动。** 桌面剪贴板允许任一获准端提供文件，兼容条件单独验证。OHDesk 机主在「供对方下载」点「选择文件」后，主控刷新并下载。机主想主动浏览另一端时，需结束本轮、交换角色。原版 Windows 的本地审批、目录范围和写盘行为由原版自身控制。

- 首版建议仅在 KX v1 验证成功后开放。原版常用的明文 IP 直连在文件模式下禁用，界面提示改用自建中继。公钥直连仅列入双 OHDesk 验收。桌面原有三种连接方式保持不变。
- 同一应用只允许一条会话、一个对端、一个正在传输的文件。远控中复制粘贴复用现有桌面连接。需要改开独立文件窗口时提示先结束，不自动断开、不复用口令、不沿用无人值守授权。
- 首版不提供目录递归、批量并发、断点续传、覆盖、远程删除或重命名、文件剪切、拖放、打印和自动打开文件。以后增加并行会话需另行解决远端输入代点审批、采屏泄露选择器和并发资源归属。

## 2. 用户流程

### 双端联动

在浏览器中打开[文件窗口联动原型](design/previews/file-pair.html#files)。同一页模拟两台开鸿设备，左侧是主控，右侧是机主。窄窗可用顶部标签切换设备，审批请求和待粘贴目标会自动切到对应端。示例码只用于本页，不能用于实际登录。

![主控粘贴二进制样本后，机主确认前已传输的文件内容为 0 B](design/previews/file-pair.png)

| 步骤 | 操作 | 核对结果 |
| --- | --- | --- |
| 1　连接 | 主控点「请求文件连接」，机主点「允许连接」 | 批准前主控看不到远端清单。默认只预选内置「项目说明.txt」，机主可在连接前撤下 |
| 2　上传 | 主控选「采样数据.bin」，按 Ctrl+C，再到远端清单按 Ctrl+V | 复制时仅保留引用。粘贴后机主看到名称与大小，文件内容保持 0 B |
| 3　接收 | 机主点「接收到收件箱」 | 524,289 字节分 5 块复制，最后一块只有 1 字节。逐字节核对通过后，文件进入机主私有收件箱 |
| 4　重新共享 | 机主另存文件，再对该副本点「加入清单」。主控点「刷新」 | 另存本身不公开文件。撤下并重新加入会产生新授权，旧引用不能用于读取 |
| 5　取回 | 主控在远端清单复制这份文件，粘贴到本机，另存收件 | 显示反向核对结果。同名时保留原件，确认后保存为「采样数据 (2).bin」。点眼睛图标可预览文本或前 48 个二进制字节 |

也可在接收前勾选「模拟下次接收内容不一致」。原型会改变下一份接收副本，核对失败后丢弃该副本，源文件仍可重试。选择「空白文件.txt」可检查 0 B 文件仍要审批。切换到[远控桌面联动](design/previews/file-pair.html#desktop)须重新授权，原有收件和已另存的副本仍在本页。重置或刷新页面会清空全部演示数据。

**验证边界**　[样本模型](design/previews/file-pair-model.js)把来源和目标保存在不同的内存缓冲区，按实际复制的字节数更新进度。逐字节比较仅用于演练，机主和主控没有跨设备读取对方磁盘的能力。正式协议中的 `digest` 只表示元数据。真实文件一致性按 FT01 在接收端另存后独立验证。演练不会建立真实连接、读取系统剪贴板或写入用户目录。

![主控从 Windows 远端下载文件的交互原型，进度为模拟数据](design/previews/file-transfer.png)

### 原型演练

在浏览器中直接打开[本地 HTML](design/previews/file-transfer.html)，无需服务器或真实连接码。页面只操作示例数据，进度和协议事件均为模拟。通过页面切换或重置时，若有进行中的任务、待核对的上传或未另存的收件，会先提示。重新加载会清空全部示例。建议先试以下三条路径。

1. [文件窗口](design/previews/file-transfer.html#client)　选中本机「现场记录.png」按 Ctrl+C，进入远端「设计资料」按 Ctrl+V。返回上级，将远端「日志样本.zip」复制到本机收件箱，断开后再点「另存为」。发送「设备说明.pdf」可体验同名改名。
2. [远控桌面](design/previews/file-transfer.html#desktop)　把本机文件复制到远端文件夹。反向复制时等到「可以粘贴」，再在本机按 Ctrl+V，或选择「改为另存」。详见[文件复制粘贴设计](file-clipboard.md)。
3. [机主审批](design/previews/file-transfer.html#host)　允许连接后，添加或撤下供下载文件。点「模拟对方上传」可分别演练拒绝与接收。收到的文件只进入私有收件箱。

点顶部「演练场景」可直接进入下表中的分支。点「重置」重演当前分支，「退出演练」返回对应的普通示例。展开底部「查看模拟流程」可查看最近 24 步，核对申请、批准、首个文件块和完成回执的次序。这里不记录文件名、路径或内容。

| 入口 | 操作 | 预期结果 |
| --- | --- | --- |
| [桌面 · 首次授权与拒绝](design/previews/file-transfer.html#desktop/permission) | 打开开关，先模拟本机授权，再模拟机主回应 | 拒绝、撤回或 60 秒未回应都保持关闭，远控可继续 |
| [桌面 · 对端不支持](design/previews/file-transfer.html#desktop/unsupported) | 点「改用文件窗口」，先取消再确认 | 取消保留远控。确认后进入独立连接页，仍要手动连接 |
| [桌面 · 剪贴板有新内容](design/previews/file-transfer.html#desktop/changed) | 复制远端「日志样本.zip」，准备中模拟本机又复制了文本 | 保留新文本，完整文件转入收件箱 |
| [桌面 · 系统无法提供粘贴](design/previews/file-transfer.html#desktop/uri) | 复制远端文件，模拟发布本机文件引用失败 | 不显示「可以粘贴」，可直接另存，无需重新下载 |
| [桌面 · 粘贴副本过期](design/previews/file-transfer.html#desktop/expiry) | 等到「可以粘贴」后点「模拟 10 分钟后」 | 旧引用失效，必须重新复制。已另存的文件不受影响 |
| [文件窗口 · 机主逐件审批](design/previews/file-transfer.html#client/approval) | 粘贴「现场记录.png」到远端，在模拟机主端拒收或允许 | 等待时文件内容为 0 B，拒收后连接可用，允许后才开始传输 |
| [文件窗口 · 收件空间不足](design/previews/file-transfer.html#client/space) | 下载后点「模拟腾出空间」，再点「从头重试」 | 预检失败不传数据，换目录或刷新后必须重选 |
| [文件窗口 · 上传回执丢失](design/previews/file-transfer.html#client/receipt) | 发送文件，等到结果未知，再点「刷新目标目录」 | 即使进度为 100% 也不报成功，不自动重发 |
| [文件窗口 · 传输中断](design/previews/file-transfer.html#client/network) | 下载时模拟断网，点「模拟重新连接」 | 清理未完成数据，旧粘贴失效，重新选择后从头传输 |
| [文件窗口 · 另存失败](design/previews/file-transfer.html#client/save) | 下载后另存，首次写入失败，再点「更换保存位置」 | 失败或取消都保留收件，成功后才移除 |

审批过程在同一页展示双方视角，便于单人评审。实机只能由对应设备的本地用户批准。传输和回执等待在演示中加速，秒数不用于评估真实链路性能。

### 主控连接远端

1. 选择「文件互传」，沿用服务器配置、设备书签和连接码输入。切换用途清空口令，隐藏清晰度、只读、键鼠和剪贴板选项。只在点「连接传文件」时发起。
2. 连接成功后，顶部固定对端、通道和「断开」。左栏「本机」展示选择器加入的文件，下方收件箱显示本轮收件。右栏「远端」展示当前目录、返回上级、刷新。首次收到的目录作为初始位置。上级导航只用于对方支持的路径，OHDesk 虚拟根没有上级。
3. **上传**　选本机文件 → Ctrl+C → 聚焦远端目标目录 → Ctrl+V 即提交上传。也可点「发送」核对目标和大小。两种入口均保留对端审批和回执。重名时只提供改名后重新发送或取消，绝不自动覆盖。发送完成后未收到匹配回执，显示「上传结果未知」。
4. **下载**　选远端普通文件 → Ctrl+C 后在本机 Ctrl+V，或点「下载」 → 收到应用私有收件箱 → 「另存为」 → 系统选择位置。取消另存仍可重试，保存成功后才显示「已保存」。网络进度与另存进度分开。
5. 任务区显示方向、文件名、已处理字节 / 总字节、进度、取消和可恢复的错误。取消任务保留健康会话，断开终止整轮。有待保存文件时明确提示其去向。

**回执丢失时如何核对**　已发出结束报文后，停止等待或断线不能断言对端保存失败。暂停重复发送。对于可浏览的 Windows 目标，刷新原目标目录，列表中的同名同大小文件只作线索，需在远端核实内容。对于 OHDesk 机主，公开清单不含私有收件，刷新无法核对，应联系机主确认。确认未收到后再手动发起新任务，审批照常执行。在「机主逐件审批」中勾选「模拟本次上传回执丢失」即可演练。

### 机主邀请对方

1. 「共享本机 → 文件互传」。可只接收，也可先用系统选择器添加供下载文件。每项显示文件名、大小和移除操作。提示「对方只能看到你在这里添加的文件。每次接收都需要你确认」。
2. 生成本轮专用连接码。验证通过后展示对方自报名称、脱敏 ID、连接方式和将公开的文件清单。点「允许本次文件互传」才返回登录成功与目录。拒绝、超时或退到后台结束待审批邀请。
3. 对方请求下载时，只允许访问当前清单。机主可撤下单项，正在发送该项则取消。对方请求上传时，显示规范化文件名、大小、来源与剩余空间。点「接收到收件箱」才允许对端发块，点「拒绝」仅结束该任务。
4. 机主可另存、丢弃收件或结束会话。接收文件不会自动出现在供下载清单中。结束网络会话后可在本地处理待保存文件。

**布局**　复用 [LayoutState](../ohos/entry/src/main/ets/shared/LayoutState.ets)、主题和双语词典。宽窗双栏，低于 780 vp 切换「本机 / 远端」单栏，低于 560 vp 把次要动作收进菜单。矮窗保持断开和取消可达。文件名保留后缀，完整名称可展开，不能只靠颜色区分方向和结果。

## 3. 连接与授权边界

现有 [主控登录](../core/src/controller.rs) 发送桌面解码能力，收到 PeerInfo 后进入 Streaming 并请求刷新画面。[机主认证](../core/src/protocol.rs) 拒绝非空登录 union，桌面权限批次还显式下发 File=false。新增桌面复制粘贴只在本轮授权后改变该权限，不开放 FileAction 文件浏览。原版文件传输有独立的 [登录与文件消息](../core/upstream/message.proto) 和 [会合类型](../core/upstream/rendezvous.proto)。保留桌面检查，在进入媒体代码前按本地选择分流。

| 步骤 | 文件模式约定 |
| --- | --- |
| 启动 | 新增独立的 FileSession 和文件状态枚举，双方的用途在启动时确定。与 `hm_begin`、`ctrl_connect` 在同一 `START_SESSION` 临界区内互查并发布会话。不得沿用会替换旧主控的启动行为。 |
| 建链 | OHDesk 发出 `PunchHoleRequest`、向 hbbs 请求 UUID、加入 hbbr 时统一显式使用 `ConnType.FILE_TRANSFER = 1`。复用两种中继响应、配置内的 hbbr、签名与 KX 校验，不接受对方指定的新地址。 |
| 接入 | [Offer::parse / apply_policy](../core/src/network.rs) 检查 `RequestRelay` 的 secure、ID、UUID 和类型。原版 `src/client.rs` 向 hbbs 回退请求 UUID 时可能省略 conn_type。仅在专用文件邀请中，允许 1 或默认值 0 进入待验证阶段，拒绝其他值。`PunchHole` 和 `FetchLocalAddr` 也未携带类型。必须在 KX 后验证 `LoginRequest.file_transfer`，不可据此开放桌面或目录。取 `(permissions >> 6) & 3`（ControlPermissions.file=3），1 或 3 拒绝，0 或 2 仍需本地授权。 |
| 登录 | 沿用 Hash 挑战应答、原有空口令提示、三次失败关闭和口令清零。主控设置 `LoginRequest.file_transfer = {dir:"", show_hidden:false}`，省略桌面 option。机主仅接收该分支，拒绝 OS 登录、桌面和其他用途，禁止重登录切换用途。 |
| 审批 | OHDesk 机主验证后发送等待审批提示，批准才发送 `LoginResponse.peer_info`，保留非空 username、platform=Linux、协议版本 1.5.5，无显示器和编解码要求。紧接着发初始目录。Windows 多会话若要求选择系统会话，首版检测到 `windows_sessions` 后提示暂不支持并退出。原版未必发 File=true，主控以登录成功和收到首份目录为就绪条件，缺目录按超时退出。 |
| 运行 | 仅放行文件白名单、必要的 TestDelay、关闭和权限收紧消息。收到 `PermissionInfo.File=false` 立即终止文件会话并清理。这里的 File 枚举值为 4，与会合策略的 3 分开。桌面侧始终拒绝通用 FileAction / FileResponse，只有完成独立授权后才允许 Cliprdr。文件窗口拒绝 Cliprdr，任何选项均不能代替本机同意。 |

会话状态为 `Idle → Connecting / Waiting → Authenticating → PendingApproval → Ready → Closing → Idle`。任一步可失败并进入 Closing。结束原因作为独立结果保存，解绑 socket、文件句柄与线程后才释放角色。沿用逐次邀请的 5 分钟有效期、登录及审批各 60 秒、批准后最长 30 分钟。每 5 秒保活，30 秒无有效回应关闭。另设 60 秒单文件审批和 30 秒数据无进展超时，等待审批期间单独计时，心跳不能延长任务期限。

## 4. RustDesk 1.5.5 单文件时序

以下 C 表示主控，H 表示机主。依据仓库固定的 [message.proto](../core/upstream/message.proto) 和本地 RustDesk 1.5.5 的 `libs/base/src/fs.rs`、`src/client/io_loop.rs`、`src/server/connection.rs`、`src/ui_cm_interface.rs`，实际互通以双机验收为准。

### 浏览与路径

- H 主动发首份 `FileResponse.dir(id=0)`。后续 C 发 `FileAction.read_dir(path, include_hidden=false)`。请求没有 ID，因此最多一个在途，按代次和期望路径匹配。浏览目录 `id<=0`，每项有非空单级名。任务清单 `id>0`，只能交到匹配的下载任务。拒绝过期结果覆盖新目录。
- OHDesk 机主仅导出虚拟根 `/`，空路径和根路径返回同一份清单，忽略原版登录时记住的旧目录和显示隐藏项偏好。每个 `/<安全基名>` 只索引本轮显式选择的只读文件句柄。收到上传请求时仅提取虚拟根下的单级目标名。始终拒绝子目录、任意本机路径、链接、盘符、UNC、父目录和非授权项。
- OHDesk 主控浏览 Windows 时，用对端平台的分隔符构造**远端**路径，只进入服务端返回的普通目录及合法盘符项。拒绝设备路径、替代数据流和链接。绝不把远端路径传给本机文件 API。
- 单个普通文件的 `receive.path` 是**包含文件名的完整目标路径**，例如 `C:\Work\清单.pdf` 或 `/清单.pdf`。`files` 仅一个 `FileEntry{entry_type:File, name:"", size, modified_time}`。空相对名仅限此语义及对应下载清单，不能用空名表示浏览条目或任意目录。时间用 Unix 秒。

### 上传，C → H

| 顺序 | 报文及动作 |
| --- | --- |
| 1 | C → H　`FileAction.receive(id, path, files, file_num=0, total_size)`，随后发 `FileResponse.digest(id, file_num=0, file_size, last_modified, is_upload=false, is_resume=false)`。 |
| 2 | H 检查清单、大小、权限与空间。OHDesk 机主此时弹出收件确认，批准并成功创建暂存后才回 `FileAction.send_confirm(offset_blk=0)`。必须显式设置 oneof，拒绝则回任务 error。 |
| 3 | 若原版 H 回 `digest(is_upload=true)`，表示目标冲突。优先根据目录在发起前发现重名。若已进入协议并遇到冲突或 `skip=true`，C 按原版单文件跳过语义发 `FileResponse.error(id, file_num=1, error="skipped")` 清理旧写任务，显示「已跳过」，不发数据。改名需新 ID。 |
| 4 | C → H　顺序发送 `FileResponse.block(file_num=0, data)`，最后一个空 block 表示文件结束，再发 `FileResponse.done(id, file_num=1)`。 |
| 5 | H 验证完整性并提交收件，H → C 回 `done(id,1)` 或 `error`。C 在收到匹配回复后显示「对端已回复完成」。这不保证 Windows 已持久化，也不保证 OHDesk 用户已经另存。 |

### 下载，H → C

| 顺序 | 报文及动作 |
| --- | --- |
| 1 | C → H　`FileAction.send(id, path, file_num=0, file_type=Generic, include_hidden=false)`。H 从已授权文件表查找并复核源文件。 |
| 2 | H → C　`FileResponse.dir(id>0, path, entries=[单文件空相对名])`，随后发 digest。C 复核所选项、清单和 digest 的大小及时间，检查空间并创建暂存，回 `send_confirm(offset_blk=0)`。 |
| 3 | H → C　数据块、空 block、`done(id,1)`。C 校验并提交后显示「已接收，待另存」。原版 C 不要求再回 done，H 发完仅显示「已发送」，不可等待不存在的确认。 |

**任务不变量**　正数 i32 任务 ID 在会话内不复用。用 `(epoch, id, direction)` 定位任务，数据和 digest 的 file_num 为 0，单文件正常完成时 done 的 file_num 为 1。零字节也要走确认、空块、done。上游 blk_id 可一直为 0，按可靠字节流顺序处理。digest 是大小和修改时间元数据，不能用作内容哈希。拒绝非零续传偏移、提前发块、提前 done、重复 EOF、跨任务写入和累计长度不符。

`准备 → 等待清单或确认 → 传输中 → 校验 / 等待回执 → 已接收 / 对端已回复完成 / 已发送`。任一步允许拒绝、取消、超时或失败。主控发 `FileAction.cancel(id)`，机主主动中止用 `FileResponse.error`。终态只提交一次，忽略已结束 ID 的迟到包。有界地记录已结束任务，持续违规或无法确认流边界时关连接。新尝试从零开始。

## 5. 文件访问、完整性与资源上限

### 系统选择器与收件箱

1. **选择源文件**　使用 API 23 `@kit.CoreFileKit` 的 `new picker.DocumentViewPicker(context)`，调用 `select({maxSelectNumber:1})`。用 `fileIo.open` 只读打开返回的 URI，对 fd 做 stat，要求可读、可定位的普通文件。名称取文件对象的 name，大小以 fd 为准。URI 不转路径，不传对端，不在 Preferences 中保存。源发生短读、增长或大小、修改时间变化时中止并要求重选。该检查无法证明源内容从未变化。
2. **句柄归属**　ArkTS 将 fd 借给 N-API，原生在返回前复制并再次校验，ArkTS 在 finally 关闭原件。副本交 Rust 独占，失败路径也只关闭一次。用不透明 token 映射对象，UI 只能引用当前会话已发布的条目。对方不得指定 fd、URI 或本地文件系统路径。
3. **接收**　仅在本机同意、空间检查通过后，独占创建 `filesDir/transfer/<随机标识>.part`，仅应用可读写。逐块校验后写入，检查短写、总量、EOF、done 和同步结果。在同一私有目录内原子提交为随机名的已收文件，提交后才能回成功。失败只清理本任务的临时文件。中断遗留的 .part 在下次启动且无活跃任务时清理，清理范围限定为应用创建的记录。
4. **另存**　点击「另存为」后调用 `save({newFileNames:[安全基名]})`，仅向用户明确选择的新目标分块写入，确认字节数、同步和关闭成功后再释放私有收件。禁止自动截断已有文件或根据文件名自行查找重名目标。提供方无法保证新建时提示更换位置。取消、空间不足、授权失效或关闭失败可重试。外部提供方可能留下不完整文件，明确提示，不能按猜测路径删除或声称跨提供方原子提交。
5. **保留与清理**　建议待保存收件仅保留至本次应用运行结束。断网、手动断开后仍可另存，离开有待保存文件的收件页要提示「另存 / 丢弃 / 返回」。关闭应用或异常退出后，下次启动清理本功能专用目录的遗留数据。在接收前展示保留范围。已另存的用户文件归用户管理。若业务要求跨重启收件箱，需另定元数据、恢复与清理规则。

**名称规则**　将浏览路径、传输逻辑路径和本地显示名分别解析。单叶名限制 1–255 个 UTF-8 字节，拒绝空名（单文件协议占位除外）、点段、斜杠、反斜杠、NUL、控制字符、双向覆盖符、冒号、Windows 保留名及非法字符、尾点或尾空格。对大小写和规范等价的重名保守拒绝或提示改名。原始名不用于私有磁盘路径。禁止把原始协议错误、名称、路径、URI、ID、连接码或内容写入日志。

### 限制与背压

下表为首轮工程预算，需按真机资源和原版报文验证后确定。MiB 和 GiB 按 1024 进位。

| 项目 | 初始值 | 超限行为 |
| --- | --- | --- |
| 单文件 / 私有收件总额 | 1 GiB / 2 GiB，最多 16 件待保存 | 接收前预留声明长度，用 `statfs.getFreeSize` 检查私有目录额外留 64 MiB，传输中仍处理实际写失败。按 u64 做溢出检查 |
| 文件清单 | 最多 16 个公开文件，远端浏览最多 1024 项，路径最多 4096 字节 | 不静默截断，提示缩小目录。过大的首份目录可能阻止浏览，需列入兼容性测试 |
| 任务 | 单任务，单轮最多 256 个 ID | 原版多选可能连续发多个任务，多余任务按对应 ID 回 Busy，不能覆盖正在进行的任务 |
| 文件帧 | 握手和登录保持 128 KiB，登录批准后文件专用帧上限 256 KiB，含协议和密文开销 | 复用同一个 Channel 的缓冲和密码状态，在读取后续帧头前切换。文件超限直接失败，禁止走桌面 `skip_oversized_frames`，不改视频或剪贴板限值 |
| 数据块 | 原始块最大 128 KiB，发送端首版不压缩。接收端兼容单帧 Zstd | 限制压缩输入、解压窗口和实际输出，窗口先取 128 KiB，拒绝尾随数据、多帧拼接、校验失败和超剩余长度。用原版压缩样本实测窗口 |
| 文件数据队列 | 每个方向最多 4 块，另设有界控制队列 | 队列满时停止预读，不能丢块。单写线程优先服务取消和心跳，保留同任务 block、EOF、done 顺序。慢盘持续阻塞按超时退出 |

[transport.rs](../core/src/transport.rs) 的文本解压有 8 KiB 和 UTF-8 约束，文件可提取通用的受限二进制解压内核，保留文本入口原语义。文件读写、摘要计算和复制在工作线程执行，禁止持会话锁跨 I/O。每次发送块、打开目标和最终提交前复查代次、授权、取消位与期限。提交和取消共用一个终态裁决，已提交收件不被晚到的取消删除。

### 生命周期

- [EntryAbility](../ohos/entry/src/main/ets/entryability/EntryAbility.ets) 增加文件模式的前后台和销毁处理。正常退后台撤销文件邀请或终止文件会话。系统选择器可能触发后台切换，选择前挂起相应操作，仅允许同一代次、同一请求的选择器返回。挂起期间不接受新任务、不传文件、不代替用户审批，允许必要保活，超时关闭。已有传输时禁用另开选择器。
- 锁屏、熄屏、系统撤权、窗口销毁、主动结束优先于选择器和任务回调。为两种文件角色接入 [ScreenGuard](../ohos/entry/src/main/cpp/host/screen_guard.h) 的事件，现有 `hm_screen_off` 只处理无人值守。订阅失败时不启动文件会话。清理必须幂等，取消阻塞 I/O、关闭 socket、撤销公开项、释放 fd，忽略旧代次回调。
- 不增加广泛存储权限。当前 [module.json5](../ohos/entry/src/main/module.json5) 与 [打包校验](../tools/App-Inputs.ps1) 包含 INTERNET、DISTRIBUTED_DATASYNC、CUSTOM_SCREEN_RECORDING 和 READ_PASTEBOARD。沿用单一 libentry.so。DISTRIBUTED_DATASYNC 只服务于现有跨设备邀请，不能授权文件访问。文件窗口内的快捷键不触发采屏和系统剪贴板授权。远控桌面的文件剪贴板按需独立授权。
- [InviteInbox.idle](../ohos/entry/src/main/ets/shared/InviteInbox.ets) 和 [Index.sessionChanged](../ohos/entry/src/main/ets/pages/Index.ets) 都要考虑文件会话。文件连接、待审批、传输或清理期间，外部邀请不得抢占窗口。仅在空闲状态处理设备表单中的邀请卡。[OHDesk/1](../ohos/entry/src/main/ets/shared/InviteCard.ets) 没有用途字段，不能作为文件邀请、文件权限或自动连接凭据。选择器、文件提供方与锁屏回调仍需在开鸿 PC 上验证。

## 6. 开发拆分与接口

| 顺序 | 涉及模块 | 完成条件 |
| --- | --- | --- |
| P0　先验证互通 | [core/upstream](../core/upstream)、[controller.rs](../core/src/controller.rs)、[network.rs](../core/src/network.rs)、[protocol.rs](../core/src/protocol.rs) | 先用合成对端复现双向报文和失败分支，确认两种中继响应及缺省 conn_type、单文件空名、Zstd 窗口、Windows 初始目录、取消及回执。用最小选择器样例验证 fd、另存和切后台。记录不一致项再定限额 |
| P1　独立会话和文件内核 | 拟增 `core/src/transfer/{mod,session,job,storage}.rs`，改 [lib.rs](../core/src/lib.rs)、[transport.rs](../core/src/transport.rs) | 共用建链、认证、分帧和计时逻辑。分离桌面协商与文件白名单，打通双 OHDesk 加密回环。文件传输不依赖视频状态或首帧，默认与单特性构建通过 |
| P2　原生绑定和清理 | 拟增 `transfer_ffi.rs`、`cpp/transfer/transfer_napi.cpp`，接入 [entry.cpp](../ohos/entry/src/main/cpp/entry.cpp)、[类型声明](../ohos/entry/src/main/cpp/types/libentry/index.d.ts)、[Build-App.ps1](../tools/Build-App.ps1) | libentry.so 新增 `transfer` 子模块，独立环境清理键。同步 C 头、符号、源文件预检和链接清单。检查三个启动入口的互斥和反向启动竞态，旧 ABI 枚举不变 |
| P3　ArkUI | [Index.ets](../ohos/entry/src/main/ets/pages/Index.ets)、[ControllerPanel](../ohos/entry/src/main/ets/controller/ControllerPanel.ets)、[HostPanel](../ohos/entry/src/main/ets/host/HostPanel.ets)，拟增 `ets/transfer/` | 复用连接表单和主题。加入用途、角色状态、审批、任务、收件与另存，以及会话内复制粘贴。桌面侧按[复制粘贴专项设计](file-clipboard.md)独立接入。导航锁检查三方状态。避开原主控连接后自动开解码线程及原机主同意即采屏的路径 |
| P4　跨端验收 | [核心测试](../tools/Test-Core.ps1)、[原生测试](../tests/native)、[双端验收](acceptance.md) | 自建中继正反向接原版，开鸿双机复测，桌面、值守和权限回归。通过后再更新 README、发布说明和支持矩阵 |

拟议 ArkTS 接口以会话快照和增量列表为主，文件内容不经过 JS。命令受理成功仅表示已排队，最终结果由快照返回。

| 接口草案 | 约束 |
| --- | --- |
| `connect(config)`、`invite(config, draft)`、`approve(epoch, allow)`、`stop(epoch)` | 启动返回不透明代次，邀请专用码不进入日志。批准只允许本次文件登录 |
| `newDraft()`、`releaseDraft(draft)`、`addSource(owner, fd, name)`、`removeSource(owner, token)` | owner 是草稿或会话代次，复制只读 fd 后返回条目 token。启动成功时从草稿原子转交到代次，离开未提交草稿即释放 |
| `list(epoch, dirToken)`、`upload(epoch, sourceToken, dirToken, leaf)`、`download(epoch, entryToken)` | 目录 token 绑定列表版本。不能把过期选择发到新目录。上传确认页显示实际目的地 |
| `decide(epoch, jobId, allow)`、`cancel(epoch, jobId)`、`status(epoch, since)` | 快照带 seq、phase、role、peerLabel、direction、jobId、bytes、total、result、可用动作。可见期间约每 200 ms 更新，终态不因 UI 暂停丢失 |
| `receipts(since)`、`saveAs(receiptToken, fd)`、`discard(receiptToken)` | 本地收件 token 和导出进度独立于网络会话，断开后仍可查询，保存期间禁止重复操作。导出完成前不丢弃原件 |

## 7. 验收清单

### 离线原型回归

在仓库根目录运行下列命令。只跑第一行即可用 Node.js 验证[样本模型](../tests/prototype/file-pair-model.test.cjs)，无需浏览器。第二行验证[双端联动](../tests/prototype/file-pair.test.cjs)和[独立场景](../tests/prototype/file-transfer.test.cjs)。

```powershell
node --test tests/prototype/file-pair-model.test.cjs
node --test tests/prototype/file-pair.test.cjs tests/prototype/file-transfer.test.cjs
```

[浏览器测试环境](../tests/prototype/browser.cjs)需要本机能解析 `playwright` 模块并可启动 Chromium 内核浏览器。可用 `OHDESK_CHROMIUM` 指定浏览器可执行文件。测试只访问本地页面，使用模拟时钟验证超时、取消、重复粘贴、故障恢复和窗口布局。默认不重写图片。维护预览时可临时设置 `OHDESK_UPDATE_PREVIEWS=1` 后执行第二行。

### 离线评审包

从仓库根目录运行 `pwsh -File tests/prototype/Export-FileTransferPreview.ps1`。[打包脚本](../tests/prototype/Export-FileTransferPreview.ps1)只收录两个页面、页面所需脚本、样式、应用图标、使用说明与许可证。输出 ZIP 路径显示在终端。完整解压后用浏览器打开 `file-pair.html`，无需 Node.js 或本地服务器。用 `file-transfer.html` 可直接进入独立场景。

复查交付包时，把环境变量 `OHDESK_PREVIEW_DIR` 临时设为解压目录的绝对路径，重新运行上面的浏览器测试。此时测试会拒绝加载该目录之外的资源，也不会更新仓库截图。

### 正式应用验收

以下 FT 用例需要应用接入和真机验证。浏览器测试通过只代表页面交互符合示例，不能证明文件字节正确、权限已生效或协议互通。

| 编号 | 场景 | 通过标准 |
| --- | --- | --- |
| FT01 | 上述三组端点及各通道，分别上传、下载 | 每条路线两方向独立记录版本、通道、文件大小、用时和错误码。接收端另存后，用测试工具比对源与目标 SHA-256，原始文件名与内容不进产品日志 |
| FT02 | 0 B、1 B、128 KiB 前后各 1 B、整块、连续多块、1 GiB、1 GiB + 1 B | 边界内内容一致，超限在传数据前拒绝。压缩文本、不可压缩二进制、中文、空格和 emoji 都覆盖 |
| FT03 | 原版拒绝文件权限、未发 File=true、登录已有旧路径、Windows 多会话、同名和多选 | 从登录成功和初始目录进入就绪，不等待显式 true。拒绝有清楚提示。跳过、`error("skipped")`、拒收、并发忙均不报成功且不误杀首任务 |
| FT04 | 错误口令、过期、明文、类型不符、服务端 file 禁止、未审批时提前请求、桌面或值守发送独立文件会话的 FileAction / FileResponse | 无目录、文件名及内容泄露，无新增文件。两类会话不互相升级，独立文件模式不启动采屏、解码、键鼠或系统剪贴板 |
| FT05 | 点段、绝对路径、双分隔符、链接、保留名、双向覆盖符、超长名称、伪造 token、清单不符 | 只可读取显式授权项，测试前后授权范围外文件不变，拒绝一切删除、建目录、打印与重命名操作 |
| FT06 | 分包、粘包、超限帧、压缩膨胀、重复空块、错 ID、提前 done、确认后源文件变化 | 无错写、越界分配或残留 .part，无假成功。对端断在最终回执前显示结果未知 |
| FT07 | 首块前、中途、EOF 后取消，写满磁盘、保存失败、断网和重连 | 终态唯一，私有暂存可回收，已提交收件可重试另存，旧会话回调无效，外部文件不被自动删除 |
| FT08 | 系统选择器前后台、用户切后台、锁屏、熄屏、进程退出、并发启动三入口 | 选择器可返回，失效选择不能复活授权，退出后无监听或句柄泄漏。待保存文件的保留说明与实测一致 |
| FT09 | 360 vp、560 vp、780 vp、宽窗和高度低于 360 vp，深浅主题及中英文 | 始终可断开和取消，文件后缀、进度、拒绝原因可见，键盘可操作 |
| FT10 | 慢盘、慢网、连续 20 轮收发及桌面回归 | 记录峰值内存、队列水位和 fd 数。队列不超限，空闲后句柄回落，测试既有桌面、无人值守和单包权限校验 |

另执行[复制粘贴专项验收](file-clipboard.md#验收)。文件窗口和桌面复制粘贴按角色、平台、方向分别记录，不以其中一项代替其余能力。

**发布条件**　上述为计划用例。通过前不宣称 Windows 互通或系统选择器适配完成。优先验证 Windows 原版与开鸿两种角色各传一个 128 KiB 不可压缩文件和一个空文件，再扩大到完整矩阵。
