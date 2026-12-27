-- Localized App Store strings; missing keys fall back to English, then to the key itself.
local STRINGS = {
    en = {
        app_store = "App Store", apps = "Apps", skills = "Skills", installed = "Installed",
        loading = "Loading…", empty = "Nothing here yet", empty_installed = "No store packages installed",
        load_more = "Load more", ready = "Ready",
        state_available = "Available", state_installed = "Installed", state_update = "Update available",
        state_local = "Local copy", state_builtin = "Built-in", state_too_large = "Too large for this device",
        install = "Install", update = "Update", remove = "Remove", replace = "Replace with store version",
        confirm_remove = "Tap again to remove", confirm_replace = "Tap again to replace local files", cancel = "Cancel",
        phase_queued = "Waiting", phase_resolve = "Preparing", phase_download = "Downloading",
        phase_verify = "Verifying", phase_commit = "Installing", phase_remove = "Removing",
        phase_fetch = "Refreshing", phase_check = "Checking updates",
        done_installed = "Installed %s", done_installed_app = "Installed %s. Open it from the Launcher.",
        done_updated = "Updated %s", done_up_to_date = "%s is up to date", done_removed = "Removed %s",
        done_checked = "Update check finished", version = "Version %s", version_update = "Version %s → %s",
        size = "%s KB", by = "by %s", peripherals = "Needs: %s", busy = "Another task is running for this package",
        err_network = "Network error. Check the connection and retry.", err_server = "Store server error. Retry later.",
        err_not_found = "Not published in the store", err_not_installed = "Not installed",
        err_builtin = "Built-in packages cannot be changed", err_local_changes = "Local files differ from the store",
        err_too_large = "Too large for this device", err_no_space = "Not enough storage",
        err_bad_bundle = "Download damaged. Retry.", err_rejected = "The device rejected this package",
        err_busy = "In use. Close it and retry.", err_storage = "Storage write failed",
        err_no_memory = "Out of memory", err_cancelled = "Cancelled", err_failed = "Operation failed",
        err_unavailable = "Store service unavailable",
        me = "Me", account = "Account", login = "Sign in", logout = "Sign out", publish = "Publish",
        state_signed_out = "Not signed in", state_signed_in = "Signed in", confirm_logout = "Tap again to sign out",
        account_hint = "Sign in to publish Apps and skills from this device.",
        account_signed_in_hint = "Packages below can be submitted for store review.",
        login_steps = "Open %s on a phone or computer, sign in and approve this code.",
        login_approve = "On your phone or computer, open the link and approve this code.",
        login_open = "Open",
        my_packages = "On this device",
        empty_publish = "No Apps or skills to publish yet",
        kind_app = "App", kind_skill = "Skill",
        state_sign_in_first = "Sign in to publish", state_publishable = "Created here",
        state_from_store = "From store", confirm_publish = "Tap again to publish",
        state_submitted = "%s submitted for review", state_uploaded = "%s uploaded as a draft",
        source_local = "Created on this device. Publishing uploads it and submits it for review.",
        source_store = "Installed from the store. Only its author can publish new versions.",
        phase_pack = "Packing", phase_prepare = "Preparing", phase_upload = "Uploading", phase_submit = "Submitting",
        phase_request = "Requesting a code", phase_authorize = "Waiting for approval", phase_account = "Signing in",
        phase_revoke = "Signing out", done_login = "Signed in as %s", done_logout = "Signed out",
        done_submitted = "%s %s submitted for review", done_uploaded = "%s %s uploaded; another version is under review",
        err_unauthorized = "Sign in again", err_denied = "Sign-in declined", err_expired = "The code expired. Try again.",
        err_quota = "Too many unpublished versions on your account", err_id_taken = "Another author already uses this id"
    },
    ["zh-cn"] = {
        app_store = "应用商店", apps = "应用", skills = "技能", installed = "已安装",
        loading = "加载中…", empty = "暂无内容", empty_installed = "尚未从商店安装任何内容",
        load_more = "加载更多", ready = "就绪",
        state_available = "可安装", state_installed = "已安装", state_update = "有更新",
        state_local = "本地版本", state_builtin = "内置", state_too_large = "超出设备限制",
        install = "安装", update = "更新", remove = "卸载", replace = "替换为商店版本",
        confirm_remove = "再次点击确认卸载", confirm_replace = "再次点击覆盖本地文件", cancel = "取消",
        phase_queued = "排队中", phase_resolve = "准备中", phase_download = "下载中",
        phase_verify = "校验中", phase_commit = "安装中", phase_remove = "卸载中",
        phase_fetch = "刷新中", phase_check = "检查更新中",
        done_installed = "已安装 %s", done_installed_app = "已安装 %s，可从桌面打开",
        done_updated = "已更新 %s", done_up_to_date = "%s 已是最新版本", done_removed = "已卸载 %s",
        done_checked = "检查更新完成", version = "版本 %s", version_update = "版本 %s → %s",
        size = "%s KB", by = "作者 %s", peripherals = "需要：%s", busy = "该项目已有任务在进行",
        err_network = "网络错误，请检查连接后重试", err_server = "商店服务异常，请稍后重试",
        err_not_found = "商店中未发布", err_not_installed = "未安装",
        err_builtin = "内置项目不可修改", err_local_changes = "本地文件与商店版本不一致",
        err_too_large = "超出设备限制", err_no_space = "存储空间不足",
        err_bad_bundle = "下载内容损坏，请重试", err_rejected = "设备拒绝了该安装包",
        err_busy = "正在使用，请关闭后重试", err_storage = "存储写入失败",
        err_no_memory = "内存不足", err_cancelled = "已取消", err_failed = "操作失败",
        err_unavailable = "商店服务不可用",
        me = "我的", account = "账号", login = "登录", logout = "退出登录", publish = "发布",
        state_signed_out = "未登录", state_signed_in = "已登录", confirm_logout = "再次点击退出登录",
        account_hint = "登录后可将本机应用和技能发布到 Skills Lab。",
        account_signed_in_hint = "下方项目可提交到商店审核。",
        login_steps = "用手机或电脑打开 %s，登录后核对并批准此代码。",
        login_approve = "请用手机或电脑打开链接，登录后批准此代码。",
        login_open = "打开",
        my_packages = "本机内容",
        empty_publish = "暂无可发布的应用或技能",
        kind_app = "应用", kind_skill = "技能",
        state_sign_in_first = "登录后可发布", state_publishable = "本机创建",
        state_from_store = "来自商店", confirm_publish = "再次点击确认发布",
        state_submitted = "%s 已提交审核", state_uploaded = "%s 已上传为草稿",
        source_local = "在本机创建。发布会上传并提交审核。",
        source_store = "从商店安装，只有作者本人可以发布新版本。",
        phase_pack = "打包中", phase_prepare = "准备中", phase_upload = "上传中", phase_submit = "提交审核中",
        phase_request = "获取代码中", phase_authorize = "等待批准", phase_account = "登录中",
        phase_revoke = "退出中", done_login = "已登录：%s", done_logout = "已退出登录",
        done_submitted = "%s %s 已提交审核", done_uploaded = "%s %s 已上传，另一个版本正在审核",
        err_unauthorized = "请重新登录", err_denied = "登录被拒绝", err_expired = "代码已过期，请重试",
        err_quota = "账号中未发布的版本过多", err_id_taken = "该 ID 已被其他作者使用"
    }
}

local text = {}

-- Returns t(key, ...) for language; extra arguments fill the string's format specifiers.
function text.new(language)
    local strings = STRINGS[language] or STRINGS.en
    return function(key, ...)
        local value = strings[key] or STRINGS.en[key] or key
        return select("#", ...) > 0 and string.format(value, ...) or value
    end
end

-- Maps a pkg error code to its message key.
function text.error_key(code)
    local key = "err_" .. tostring(code)
    return STRINGS.en[key] and key or "err_failed"
end

return text
