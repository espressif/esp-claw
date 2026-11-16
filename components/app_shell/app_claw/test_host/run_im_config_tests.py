#!/usr/bin/env python3
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
with tempfile.TemporaryDirectory(prefix='claw-im-config-') as directory:
    d = Path(directory)
    (d/'sdkconfig.h').write_text(''.join('#define CONFIG_APP_CLAW_IM_'+p+' 1\n' for p in ('TG','QQ','FEISHU','WECHAT','LOCAL')))
    includes = [d, HERE.parent/'include', ROOT/'components/foundation/claw_hw_registry/include', ROOT/'components/foundation/settings/include', ROOT/'application/edge_agent/managed_components/espressif__cjson/cJSON']
    includes += [ROOT/'components/lua_modules/lua_module_im/src']
    includes += [ROOT / 'components/runtime/claw_lua_runtime/test_host/include']
    sources_extra = [ROOT/'components/lua_modules/lua_module_im/src'/name for name in ('telegram_settings.c','qq_settings.c','feishu_settings.c','wechat_settings.c')]
    includes += [ROOT/'components/foundation/claw_utils/include']
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    sources = [HERE/'test_im_config.c', HERE.parent/'app_im_gateway.c', ROOT/'components/foundation/settings/settings_schema.c', ROOT/'components/foundation/claw_utils/src/claw_json.c']
    subprocess.run(command + ['-I'+str(p) for p in includes] + list(map(str,sources + sources_extra)) + ['-o', str(d/'test')], check=True)
    subprocess.run([str(d/'test')], check=True)
