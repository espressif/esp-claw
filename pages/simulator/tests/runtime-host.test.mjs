import assert from 'node:assert/strict'
import test from 'node:test'
import { RuntimeHost } from '../src/runtime-host.ts'

function setupDomStub() {
  const listeners = new Map()
  const posted = []
  const contentWindow = {
    postMessage(payload, targetOrigin) {
      posted.push({ payload, targetOrigin })
    },
  }
  const iframe = { src: '', contentWindow }

  globalThis.window = {
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, [])
      listeners.get(type).push(fn)
    },
  }
  const dispatchMessage = (data) => {
    for (const fn of listeners.get('message') || []) {
      fn({ source: contentWindow, data })
    }
  }
  return { iframe, posted, dispatchMessage }
}

test('RuntimeHost correlates screenshot requests and cleans up on error or timeout', async () => {
  const { iframe, posted, dispatchMessage } = setupDomStub()
  const states = []
  const logs = []
  const host = new RuntimeHost(iframe, {
    onState: (state, detail) => states.push({ state, detail }),
    onLog: (msg, kind) => logs.push({ msg, kind }),
  })

  await assert.rejects(() => host.captureScreenshot(50), /not ready/)

  dispatchMessage({ type: 'esp-claw-sim:ready', width: 320, height: 240 })
  assert.equal(states[0].state, 'ready')

  const shotPromise = host.captureScreenshot(200)
  assert.equal(posted[0].payload.type, 'esp-claw-sim:screenshot')
  dispatchMessage({
    type: 'esp-claw-sim:screenshotResult',
    requestId: posted[0].payload.requestId,
    dataUrl: 'data:image/png;base64,iVBORw0KGgo=',
    width: 320,
    height: 240,
  })
  const shot = await shotPromise
  assert.deepEqual(shot, {
    dataUrl: 'data:image/png;base64,iVBORw0KGgo=',
    width: 320,
    height: 240,
  })

  const failPromise = host.captureScreenshot(200)
  dispatchMessage({
    type: 'esp-claw-sim:screenshotResult',
    requestId: posted[1].payload.requestId,
    error: 'canvas unavailable',
  })
  await assert.rejects(() => failPromise, /canvas unavailable/)

  await assert.rejects(() => host.captureScreenshot(20), /timed out/)

  host.stop()
  assert.equal(posted.at(-1).payload.type, 'esp-claw-sim:stop')
  assert.ok(logs.some((entry) => entry.msg === 'runtime ready'))
})
