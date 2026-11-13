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
    includes = [d, HERE.parent/'include', ROOT/'components/common/claw_hw_registry/include']
    includes += [ROOT/'components/claw_modules'/p/'include' for p in ('claw_im_platform','claw_im_gateway','claw_im_local')]
    includes += [ROOT/'components/claw_modules/claw_lua_runtime/test_host/include']
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    sources = [HERE/'test_im_config.c', HERE.parent/'app_im_gateway.c', HERE.parent/'app_service_config.c']
    subprocess.run(command + ['-I'+str(p) for p in includes] + list(map(str,sources)) + ['-o', str(d/'test')], check=True)
    subprocess.run([str(d/'test')], check=True)
