#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Optional interoperability check with the official Python MCP 1.x SDK."""
import argparse
import asyncio
from importlib.metadata import version
import json
from pathlib import Path
from mcp import ClientSession
from mcp.client.streamable_http import streamable_http_client


async def verify(url, report):
    checks = []
    async with streamable_http_client(url) as (read, write, _):
        async with ClientSession(read, write) as session:
            initialized = await session.initialize()
            tools = await session.list_tools()
            assert any(tool.name == 'lua.start' for tool in tools.tools)
            assert all(any(tool.name == name for tool in tools.tools) for name in ['app.install', 'app.start', 'app.stop'])
            checks.append('typed tool catalogue')
            resources = await session.list_resources()
            assert any(str(resource.uri) == 'espclaw://lua/guide' for resource in resources.resources)
            await session.read_resource('espclaw://lua/guide')
            checks.append('standard resource listing and reading')
            async def call(name, args=None):
                result = await session.call_tool(name, args or {})
                assert not result.isError, result
                assert isinstance(result.structuredContent, dict)
                return result.structuredContent
            await call('device.describe')
            await call('lua.modules')
            await call('lua.jobs')
            await call('app.reference',dict(topic='guide',max_bytes=128))
            await call('app.list')
            checks.append('structured objects accepted by SDK models')
            templates = await session.list_resource_templates()
            assert any(t.uriTemplate == 'espclaw://lua/docs/{module}/sections/{section}'
                       for t in templates.resourceTemplates)
            long_doc = await session.read_resource('espclaw://lua/docs/display')
            assert len(long_doc.contents[0].text.encode()) > 8192
            project = await session.read_resource('espclaw://app/quickstart')
            assert json.loads(project.contents[0].text) == await call('app.reference', dict(topic='quickstart'))
            checks.append('App quickstart and long and sectional resources')
            source = "print('SDK_OK'); return {answer=args.value}"
            uploaded = await call('lua.upload', dict(name='sdk.lua', content=source))
            await call('lua.check', dict(path=uploaded['path']))
            receipt = await call('lua.start', dict(path=uploaded['path'], args=dict(value=42)))
            for _ in range(100):
                job = await call('lua.jobs', dict(job_id=receipt['job_id']))
                if job['status'] == 'done': break
                await asyncio.sleep(.03)
            assert job['value']['answer'] == 42
            logs = await call('lua.logs', dict(job_id=receipt['job_id']))
            assert 'SDK_OK' in logs['log']
            await call('lua.remove', dict(path=uploaded['path']))
            checks.append('upload, preflight, asynchronous execution, logs and cleanup')
    result = dict(ok=True, sdk=version('mcp'), protocol=initialized.protocolVersion, checks=checks)
    report.parent.mkdir(parents=True, exist_ok=True)
    report.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url', help='Full MCP endpoint including port and /mcp')
    parser.add_argument('--report', type=Path, required=True)
    args = parser.parse_args()
    asyncio.run(verify(args.url, args.report))
