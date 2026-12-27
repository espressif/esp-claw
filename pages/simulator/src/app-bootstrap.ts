import type { LoadedApp } from './types'

function luaString(value: string): string {
  return '"' + Array.from(new TextEncoder().encode(value), (byte) => `\\${String(byte).padStart(3, '0')}`).join('') + '"'
}

function jsonArgs(value: unknown): string {
  return JSON.stringify(value, (_key, item) => {
    if (typeof item === 'number' && !Number.isFinite(item)) throw new Error('App arguments must be JSON values')
    return item
  })
}

// Must match the firmware job setup: args come through its JSON decoder and package.path holds only the entry directory.
export function buildAppBootstrap(app: LoadedApp): string {
  const entry = `${app.virtualRoot}/${app.entry}`
  const dir = entry.slice(0, entry.lastIndexOf('/'))
  const args = { ...app.manifest.args, ...app.simulatorMocks.args }
  return `args=require("json").decode(${luaString(jsonArgs(args))})
package.path=${luaString(`${dir}/?.lua;${dir}/?/init.lua`)}
package.loaded.app={id=function() return ${luaString(app.manifest.id)} end}
package.loaded.runtime={context=function() return {script_path=${luaString(entry)}} end}
package.preload.app_data=function() return dofile("/system/scripts/builtin/lib/app_data.lua") end
return dofile(${luaString(entry)})
`
}
