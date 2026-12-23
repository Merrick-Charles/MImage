# MImageNew 本地 AI 服务（开发阶段）

当前实现 DINO 视觉向量的单机 sidecar、批量排队、暂停/恢复/失败重试，以及内部 ID 和外部文件的精确相似查询。设置页可以一键启动并连接服务，也可选择软件启动时自动连接；手动连接仍作为高级选项。搜索结果界面和自动图库同步尚未接入。原 S0–S6 计划及最新状态见 `../docs/eagle-reference/ai-research/implementation-plan.md`。

## 环境与验证

项目现有 `.venv-ai` 为 Python 3.12，已安装 `requirements.txt` 所列依赖及 PyTorch CUDA 版本；`requirements-local.lock.txt` 记录安装快照。PyTorch、torchvision 应单独按目标设备和官方索引安装，锁文件并非离线安装包。权重默认不复制到本目录，DINO 加载器接收模型目录参数；`assets/` 是已经锁定的投影矩阵。

在项目根目录的 PowerShell 中运行测试：

```powershell
& .\.venv-ai\Scripts\python.exe -m unittest ai_service.test_engine ai_service.test_http -v
& .\.venv-ai\Scripts\python.exe -m ai_service.verify_service --model-dir "$env:APPDATA\Eagle\Plugins\ai-search\models\facebook-dinov3-vitb16" --reference-dir .\docs\eagle-reference\ai-research\runtime-probe --device cpu
```

第二条仅使用临时 sidecar 和两张合成图，验证真实模型的内部 ID / 外部图检索与过滤；不访问用户图库。首次加载模型需要等待。

编译并验证 C++ 客户端和独立服务进程：

```powershell
msbuild .\tools\AiClientProbe.vcxproj /p:Configuration=Debug /p:Platform=x64 /m /v:minimal
& .\.venv-ai\Scripts\python.exe -m ai_service.verify_process --model-dir "$env:APPDATA\Eagle\Plugins\ai-search\models\facebook-dinov3-vitb16" --reference-dir .\docs\eagle-reference\ai-research\runtime-probe --probe .\_verify_build\ai-client-probe\AiClientProbe.exe
```

在 Visual Studio Developer PowerShell 中运行以上命令。测试创建临时数据库并启动自己持有的服务进程，测试结束后关闭进程。服务可通过 `--port 0 --ready-json` 让操作系统分配端口并在 stdout 报告绑定结果；客户端必须继续验证 `/health` 才能确认服务就绪。令牌只经子进程环境传递，不放在命令行或握手输出中。

## 手动启动开发服务

复制步骤及设置页连接方法另见 [AI 服务启动与令牌](../docs/eagle-reference/ai-research/AI服务启动与令牌.md)。

```powershell
$env:AI_SERVICE_TOKEN = & .\.venv-ai\Scripts\python.exe -c "import secrets; print(secrets.token_urlsafe(32))"
# 在当前终端查看并复制令牌，勿分享给他人；然后再启动服务。
$env:AI_SERVICE_TOKEN
& .\.venv-ai\Scripts\python.exe -m ai_service.server --catalog-id 'example-catalog' --sidecar "$env:TEMP\mimagenew-ai-example\index.db" --model-dir "$env:APPDATA\Eagle\Plugins\ai-search\models\facebook-dinov3-vitb16" --projection-dir .\ai_service\assets --device cpu --port 38780
```

在 MImageNew 的 Settings → AI 搜索中展开“手动连接（高级）”，输入端口 `38780` 和刚才生成的令牌，点击“连接 / 刷新状态”。成功连接后可查看该服务的 catalog 和任务数量，并暂停、恢复或重试失败任务。端口可持久保存，令牌在软件运行期间保留在内存中；更改端口或令牌后需要重新连接。手动服务重启后如果生成了新令牌，需要重新输入。这个示例使用临时目录和示例图库，不会自动导入 MImageNew 的照片。

只监听 `127.0.0.1`，请求需 `Authorization: Bearer <AI_SERVICE_TOKEN>`；不要将令牌存入代码或日志。同一 sidecar 只允许一个服务进程打开。客户端提交 `item_id`、绝对图片路径及 `revision`；源文件变化或删除由客户端重新提交或明确删除。`/status` 提供计数和前 20 个错误；`/jobs/pause`、`/jobs/resume`、`/jobs/retry-failed` 控制任务。`/search/item` 和 `/search/image` 的 `allowed_ids` 在排名前过滤。服务停止时，当前推理最多等待 30 秒；仍运行的推理会在进程结束时中止，启动时恢复未完成任务。

限制：当前只是开发接口，未实现自动对账、模型管理、规模优化、生产部署、隐私权限隔离或搜索结果 UI；不能作为完整可发行功能。一键启动的服务由应用的 Job Object 管理，手动启动的服务由用户自行管理。设置页操作时校验服务所报告的 catalog 身份；宿主必须保证不同图库使用不同的 catalog ID。文件变更检测使用大小与 mtime，不能检测刻意保持两者不变的内容更改。若原目录为 RAW 等 Pillow 不支持的格式，需宿主提供已正确旋转的缩略图路径。索引只使用 NumPy 精确扫描，并不声称使用已安装的 FAISS。
