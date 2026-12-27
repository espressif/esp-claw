# ESP-Claw Web 模拟器

在浏览器中运行 Lua display/LVGL App。可从 Skills Lab v3 的项目列表或版本详情进入，也可在模拟器首页点击 **Open Local App** 打开本机的 `.espbundle` 或 `.lua` 文件。

## 本地运行

安装 Docker、Node.js 24 和 pnpm 后，在仓库根目录执行：

```bash
./pages/simulator/run-local.sh
```

访问 <http://localhost:5173/>。远程使用 VS Code 时转发 5173 端口。按 Ctrl+C 停止服务，编译缓存、运行时文件、前端依赖和 Docker 镜像会保留。

彻底清理模拟器依赖、构建输出和 Docker 镜像：

```bash
./pages/simulator/run-local.sh --clean
```

## App 加载和运行

- Skills Lab v3 链接通过 `source=skills-lab-v3`、`project`、`version`、`version_id`、可选的 `runtime_id` 和 `metadata` 指定版本。模拟器从配置的站点获取版本详情，只运行已发布且启用模拟的 App。请从 Skills Lab 重新打开旧的 `?app=...` 链接所指的项目。
- 模拟器使用版本详情中的 `bundle_url` 下载完整 ESPCLAW v1 包，检查长度和 SHA-256。链接中的 `bundle` 和 `manifest` 仅作提示，无需单独请求资源清单。加载后点击 **Run**。
- 本地文件在浏览器内读取。独立 App 包根目录需要包含 `launcher.json`、指定的 Lua 入口及引用的图标。本地调试无需发布或设置 `catalog.simulator`。单个 Lua 文件可直接运行，含依赖的项目请使用完整包。
- 两种来源的包都检查文件表、路径、CRC32 和启动清单。App 文件挂载到模拟器存储根目录的 `apps/<id>` 下。切换或重启会重新挂载包文件，`app_data` 按 ID 保存到当前页面的内存文件系统，刷新页面后清空。
- `launcher.json.args` 传入 Lua 全局 `args`，`simulator/mock.json.args` 可覆盖同名顶层字段。`package.path` 仅包含入口脚本所在目录。HTTP mock 使用 `HTTP <status>\n<body>`，页面在配置能力 mock 时标注示例数据。

## 构建与测试

WASM 运行时和原生 Emscripten 构建方式见 [运行时说明](../../tools/lua_lvgl_web_sim/README.md)。手动编译后在本目录执行 `pnpm copy-runtime`，默认从 `build/lua_lvgl_web_sim` 复制，可用 `SIMULATOR_BUILD_DIR` 覆盖。原生与 Docker 构建使用独立的 CMake 缓存目录。执行 `pnpm test` 和 `pnpm build` 验证前端。修改 C、运行时 Lua 或 HTML shell 后需重建并复制 WASM 运行时。
