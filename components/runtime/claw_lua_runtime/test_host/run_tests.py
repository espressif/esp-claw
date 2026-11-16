#!/usr/bin/env python3
"""Build the real Lua sources with ASan/UBSan under both Lua numeric ABIs."""
import os
import argparse
import json
import random
from pathlib import Path
import subprocess
import tempfile
import shutil

HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[4]
COMPONENT = HERE.parent
MANAGED = REPO / "application/edge_agent/managed_components"
LUA = MANAGED / "espressif__lua/lua"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--suite", choices=("all", "value", "runtime", "business"), default="all")
    suite = parser.parse_args().suite
    sources = sorted(p for p in LUA.glob("*.c") if p.name not in {"lua.c", "luac.c", "onelua.c"})
    if not sources:
        raise SystemExit("Resolve edge_agent managed Lua dependencies before running tests")
    sources += [REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_value.c', REPO / 'components/runtime/claw_lua_runtime/test_host/test_value.c']
    script = REPO / "components/lua_modules/lua_module_json/test/json_roundtrip.lua"
    with tempfile.TemporaryDirectory(prefix="claw-lua-value-") as directory:
        rng = random.Random(427)

        def value(depth=0):
            choice = rng.randrange(4 if depth >= 4 else 6)
            if choice == 0:
                return None
            if choice == 1:
                return bool(rng.randrange(2))
            if choice == 2:
                return rng.randrange(-2147483648, 2147483648)
            if choice == 3:
                return "".join(rng.choice('abc搜索😀\\"\n\x00') for _ in range(rng.randrange(30)))
            if choice == 4:
                return [value(depth + 1) for _ in range(rng.randrange(8))]
            return {f"key{i}": value(depth + 1) for i in range(rng.randrange(8))}

        cases = [{"case": i, "value": value()} for i in range(200)]
        oracle = Path(directory) / "oracle.lua"
        oracle.write_text('local json = require("json")\n' + "\n".join(
            "print(json.encode(json.decode([=[" + json.dumps(case, ensure_ascii=True) + "]=])))"
            for case in cases))
        for bits in ((1, 0) if suite in ("all", "value") else ()):
            binary = Path(directory) / f"value-{bits}"
            cmd = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra",
                   "-Werror", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                   f"-DLUA_32BITS={bits}", "-I" + str(LUA),
                   "-I" + str(REPO / 'components/runtime/claw_lua_runtime/include')]
            subprocess.run(cmd + list(map(str, sources)) + ["-lm", "-ldl", "-o", str(binary)], check=True)
            subprocess.run([str(binary), str(script)], check=True)
            output = subprocess.run([str(binary), str(oracle)], check=True, capture_output=True, text=True)
            decoded = [json.loads(line) for line in output.stdout.splitlines()[:-1]]
            assert decoded == cases, "Lua round trips differ from Python's JSON parser"
            print(f"200 independent JSON oracle cases passed (LUA_32BITS={bits})")

        if suite == "value":
            return
        cjson = MANAGED / "espressif__cjson/cJSON"
        thread = REPO / "components/lua_modules/lua_module_thread"
        runtime_sources = [p for p in sources if p.name != "test_value.c"]
        runtime_sources += [cjson / "cJSON.c", REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_vm.c',
                            COMPONENT / 'src/claw_lua_development.c', REPO / 'components/foundation/claw_hw_registry/src/claw_hw_registry.c',
                            REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_runtime.c', REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_result.c', REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_buffer.c',
                            REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', REPO / 'components/runtime/claw_lua_runtime/test_host/test_runtime.c',
                            thread / "src/lua_module_thread.c", thread / "src/thread_job.c", thread / "src/thread_sync.c"]
        binary = Path(directory) / "runtime"
        cmd = [os.environ.get("CC", "cc"), "-std=gnu11", "-D_GNU_SOURCE", "-g", "-Wall", "-Wextra", "-Werror",
               "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-DLUA_32BITS=1",
               "-I" + str(REPO / 'components/runtime/claw_lua_runtime/test_host/include'), "-I" + str(LUA), "-I" + str(cjson),
               "-I" + str(REPO / 'components/runtime/claw_lua_runtime/include'), "-I" + str(thread / "src"),
               "-I" + str(REPO / 'components/foundation/claw_utils/include'),
               "-I" + str(REPO / "components/foundation/claw_hw_registry/include")]
        if suite in ("all", "runtime"):
            subprocess.run(cmd + list(map(str, runtime_sources)) + ["-Wl,--wrap=mkdir", "-lm", "-ldl", "-pthread", "-o", str(binary)], check=True)
            shutil.copytree(thread / "test_apps/thread_smoke_test/main/lua", Path(directory) / "data/thread_test")
            subprocess.run([str(binary), directory], check=True)
        if suite == "runtime":
            return
        modules = REPO / "components/lua_modules"
        business = [p for p in runtime_sources if p.name != "test_runtime.c"]
        for name in ("http", "web_search", "storage", "runtime", "llm_inspect", "system"):
            component = modules / ("lua_module_" + name)
            business += sorted(p for p in (component / "src").glob("*.c") if p.name not in {"llm_inspect_media.c", "claw_time_sync.c"})
            cmd += ["-I" + str(component / "src")]
        business += [REPO / 'components/foundation/claw_utils/src/claw_http_policy.c', REPO / 'components/runtime/claw_lua_runtime/test_host/test_business.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_http.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_inspect_media.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_system.c']
        cmd += ["-I" + str(REPO / 'components/lua_modules/lua_module_system/src')]
        binary = Path(directory) / "business-tests"
        subprocess.run(cmd + list(map(str, business)) + ["-lm", "-ldl", "-pthread", "-o", str(binary)], check=True)
        shutil.copytree(modules / "lua_module_runtime/lib", Path(directory) / "business", dirs_exist_ok=True)
        shutil.copy(HERE / "development.lua", Path(directory) / "business/development.lua")
        subprocess.run([str(binary), directory, str(REPO / 'components/runtime/claw_lua_runtime/test_host/business.lua'),
            str(modules / "lua_module_skill/skills/skills_lab_downloader/scripts/download_package.lua")], check=True)


if __name__ == "__main__":
    main()
