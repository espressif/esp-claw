import './style.css'
import { buildWebUrl, labOrigin, readSimulatorParams } from './params'
import { appStorageRoot, inferLuaPeripherals, loadApp, loadLocalBundle } from './app-loader'
import { RuntimeHost } from './runtime-host'
import type { LoadedApp } from './types'

const app = document.querySelector<HTMLDivElement>('#app')
if (!app) throw new Error('missing #app')
const appRoot = app

let loadedApp: LoadedApp | null = null
let runtime: RuntimeHost | null = null
let runtimeReady = false
let loadingApp = false
let loadGeneration = 0
let runtimeRunning = false
let guideStepIndex = -1

const guideIcons = {
  display: `
    <svg viewBox="0 0 72 64" aria-hidden="true">
      <rect class="guide-monitor-frame" x="7" y="7" width="58" height="42" rx="5"></rect>
      <path class="guide-monitor-area" d="M17 17h12M17 17v10M55 17H43M55 17v10M17 39h12M17 39V29M55 39H43M55 39V29"></path>
      <path class="guide-monitor-stand" d="M36 49v8M24 58h24"></path>
    </svg>
  `,
  run: `
    <svg viewBox="0 0 48 48" aria-hidden="true">
      <path class="guide-run-shape" d="M18 13.5 36 24 18 34.5z"></path>
    </svg>
  `,
  stop: `
    <svg viewBox="0 0 48 48" aria-hidden="true">
      <rect class="guide-stop-shape" x="14" y="14" width="20" height="20" rx="2"></rect>
    </svg>
  `,
}

const guideSteps = [
  {
    target: '#displayControls',
    icon: 'display' as const,
    title: 'Adjust the display',
    description: 'Set Width and Height, then click Apply to resize the simulator.',
  },
  {
    target: '#run',
    icon: 'run' as const,
    title: 'Run the App',
    description: 'Click Run to load the program and start the simulation.',
  },
  {
    target: '#stop',
    icon: 'stop' as const,
    title: 'Stop the program',
    description: 'Once the App is running, click Stop to end it safely.',
  },
]

function escapeHtml(value: string): string {
  return value
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;')
    .replaceAll("'", '&#39;')
}

function safeLocalScriptName(name: string): string {
  const cleaned = name.trim().replaceAll('\\', '/').split('/').pop() || 'local_script.lua'
  return cleaned.replace(/[^A-Za-z0-9._-]/g, '_') || 'local_script.lua'
}

async function createLocalApp(file: File): Promise<LoadedApp> {
  if (/\.espbundle$/i.test(file.name)) return loadLocalBundle(file)
  if (!/\.lua$/i.test(file.name)) throw new Error('Choose a .lua or .espbundle file.')
  const name = safeLocalScriptName(file.name)
  const localAppId = name.replace(/\.lua$/i, '').replace(/[^A-Za-z0-9_-]/g, '_').slice(0, 63) || 'local_script'
  const content = new Uint8Array(await file.arrayBuffer())
  const text = new TextDecoder().decode(content)
  const entry = `scripts/${name}`
  const files = [{ path: entry, content, text }]

  return {
    manifest: {
      schema_version: 1,
      id: localAppId,
      display_name: name,
      entry,
    },
    files,
    entry,
    virtualRoot: appStorageRoot(localAppId),
    peripherals: inferLuaPeripherals(files),
    capabilityMocks: {},
    simulatorMocks: {},
  }
}

function renderShell(): HTMLIFrameElement {
  appRoot.innerHTML = `
    <div class="sim-page">
      <header class="site-header">
        <a class="brand" href="${escapeHtml(labOrigin)}/" target="_blank" rel="noreferrer">
          <img class="brand-logo" src="./logo.svg" alt="ESP-Claw" />
          <span class="brand-divider">|</span>
          <span>
            <strong>App Simulator</strong>
            <small>Lua LVGL Web Runtime</small>
          </span>
        </a>
        <div class="header-actions">
          <button id="guideButton" class="btn-secondary" type="button">Guide</button>
          <button id="localUploadButton" class="btn-secondary" type="button">Open Local App</button>
          <a id="sourceLink" class="btn-secondary is-hidden" href="#" target="_blank" rel="noreferrer">View on Skills Lab</a>
          <input id="localUpload" class="file-input" type="file" accept=".lua,.espbundle" />
        </div>
      </header>

      <main class="workspace">
        <section class="preview" aria-label="Simulator display">
          <div class="device-shell">
            <iframe id="runtime" title="ESP-Claw Lua LVGL runtime" allow="camera; autoplay"></iframe>
            <div id="previewLoading" class="preview-loading" role="status" aria-label="Loading runtime">
              <span>Loading</span>
              <span class="loading-dots" aria-hidden="true">
                <span>.</span><span>.</span><span>.</span>
              </span>
            </div>
            <button id="previewRun" class="preview-run" type="button" hidden>
              <span class="preview-run-icon" aria-hidden="true">
                <svg viewBox="0 0 48 48">
                  <path d="M18 13.5 36 24 18 34.5z"></path>
                </svg>
              </span>
              <span>Run App</span>
            </button>
          </div>
        </section>

        <aside class="control-panel">
          <section class="panel-section">
            <p class="eyebrow">Online Experience</p>
            <h1 id="appName">Loading App...</h1>
            <p id="appDescription" class="description">Preparing simulator runtime.</p>
            <div id="categoryTags" class="tag-list"></div>
          </section>

          <section class="panel-section">
            <div class="run-row">
              <button id="run" class="btn-primary" type="button" disabled>Run</button>
              <button id="stop" class="btn-secondary" type="button" disabled>Stop</button>
            </div>
            <div id="status" class="status is-loading">Preparing runtime...</div>
          </section>

          <section id="displayControls" class="panel-section">
            <div class="section-title">
              <span>Display</span>
              <button id="screenshot" class="link-button" type="button" disabled>Screenshot</button>
            </div>
            <div class="resolution-row">
              <label>
                <span class="label">Width</span>
                <input id="displayWidth" type="number" min="64" max="2048" step="1" value="800" />
              </label>
              <label>
                <span class="label">Height</span>
                <input id="displayHeight" type="number" min="64" max="2048" step="1" value="480" />
              </label>
              <button id="applyResolution" class="btn-secondary" type="button" disabled>Apply</button>
            </div>
          </section>

          <section id="motionControls" class="panel-section" hidden>
            <div class="section-title">Motion · 倾斜控制</div>
            <div id="motionStick" class="motion-stick" tabindex="0" role="group" aria-label="倾斜摇杆" aria-describedby="motionHint">
              <span class="motion-knob"></span>
            </div>
            <p id="motionHint" class="motion-hint">拖动倾斜 · 松手回中 · 支持方向键</p>
            <div class="motion-actions">
              <button id="motionShake" class="btn-secondary" type="button">Shake · 摇动</button>
              <button id="motionFlip" class="btn-secondary" type="button">Flip · 翻转</button>
              <button id="motionReset" class="btn-secondary" type="button">Reset · 归零</button>
            </div>
          </section>

          <section class="panel-section info-grid">
            <div>
              <span class="label">Entry</span>
              <strong id="entryPath">-</strong>
            </div>
            <div>
              <span class="label">Files</span>
              <strong id="fileCount">-</strong>
            </div>
            <div>
              <span class="label">Source</span>
              <strong id="sourceName">Skills Lab</strong>
            </div>
          </section>

          <section class="panel-section log-section">
            <div class="section-title">
              <span>Runtime Log</span>
              <button id="clearLog" class="link-button" type="button">Clear</button>
            </div>
            <ol id="log" class="log"></ol>
          </section>
        </aside>
      </main>
    </div>
    <div id="guideOverlay" class="guide-overlay" role="dialog" aria-modal="true" aria-labelledby="guideTitle" hidden>
      <div class="guide-shade" data-shade="top"></div>
      <div class="guide-shade" data-shade="right"></div>
      <div class="guide-shade" data-shade="bottom"></div>
      <div class="guide-shade" data-shade="left"></div>
      <div id="guideSpotlight" class="guide-spotlight"></div>
      <svg class="guide-arrow" aria-hidden="true">
        <defs>
          <marker id="guideArrowHead" markerWidth="10" markerHeight="10" refX="8" refY="5" orient="auto">
            <path d="M 0 0 L 10 5 L 0 10 z"></path>
          </marker>
        </defs>
        <path id="guideArrowPath" marker-end="url(#guideArrowHead)"></path>
      </svg>
      <section id="guideCard" class="guide-card">
        <div id="guideIcon" class="guide-icon" aria-hidden="true"></div>
        <div>
          <span id="guideStepLabel" class="guide-step-label"></span>
          <h2 id="guideTitle"></h2>
          <p id="guideDescription"></p>
        </div>
      </section>
      <div class="guide-footer">
        <div id="guideDots" class="guide-dots" aria-hidden="true">
          ${guideSteps.map(() => '<span></span>').join('')}
        </div>
        <span id="guideHint"></span>
      </div>
    </div>
  `

  return document.querySelector<HTMLIFrameElement>('#runtime')!
}

function appendLog(message: string, kind: 'info' | 'error' = 'info'): void {
  const log = document.querySelector<HTMLOListElement>('#log')
  if (!log) return
  const item = document.createElement('li')
  item.className = kind === 'error' ? 'error' : ''
  item.textContent = `${new Date().toLocaleTimeString()} ${message}`
  log.appendChild(item)
  log.scrollTop = log.scrollHeight
}

function setStatus(message: string, state: 'loading' | 'ready' | 'running' | 'error' = 'ready'): void {
  const el = document.querySelector<HTMLDivElement>('#status')
  if (!el) return
  el.textContent = message
  el.className = `status is-${state}`
}

function setRunning(isRunning: boolean): void {
  runtimeRunning = isRunning
  const runButton = document.querySelector<HTMLButtonElement>('#run')
  const previewRunButton = document.querySelector<HTMLButtonElement>('#previewRun')
  const previewLoading = document.querySelector<HTMLElement>('#previewLoading')
  const stopButton = document.querySelector<HTMLButtonElement>('#stop')
  const screenshotButton = document.querySelector<HTMLButtonElement>('#screenshot')
  const applyResolutionButton = document.querySelector<HTMLButtonElement>('#applyResolution')
  const widthInput = document.querySelector<HTMLInputElement>('#displayWidth')
  const heightInput = document.querySelector<HTMLInputElement>('#displayHeight')
  const canRun = Boolean(!isRunning && !loadingApp && loadedApp && runtimeReady)
  const isPreparing = !isRunning && loadingApp
  runButton?.toggleAttribute('disabled', !canRun)
  previewRunButton?.toggleAttribute('hidden', !canRun)
  previewLoading?.toggleAttribute('hidden', !isPreparing)
  stopButton?.toggleAttribute('disabled', !isRunning)
  screenshotButton?.toggleAttribute('disabled', !runtimeReady)
  applyResolutionButton?.toggleAttribute('disabled', isRunning || !runtimeReady)
  widthInput?.toggleAttribute('disabled', isRunning || !runtimeReady)
  heightInput?.toggleAttribute('disabled', isRunning || !runtimeReady)
}

function setDisplayResolution(width: number, height: number): void {
  const widthInput = document.querySelector<HTMLInputElement>('#displayWidth')
  const heightInput = document.querySelector<HTMLInputElement>('#displayHeight')
  const deviceShell = document.querySelector<HTMLElement>('.device-shell')
  if (widthInput) widthInput.value = String(width)
  if (heightInput) heightInput.value = String(height)
  deviceShell?.style.setProperty('--device-aspect', `${width} / ${height}`)
  deviceShell?.style.setProperty('--device-ratio', String(width / height))
}

function applyRequestedResolution(): void {
  const widthInput = document.querySelector<HTMLInputElement>('#displayWidth')
  const heightInput = document.querySelector<HTMLInputElement>('#displayHeight')
  const width = Math.max(64, Math.min(2048, Number.parseInt(widthInput?.value || '800', 10) || 800))
  const height = Math.max(64, Math.min(2048, Number.parseInt(heightInput?.value || '480', 10) || 480))
  setDisplayResolution(width, height)
  runtime?.setResolution(width, height)
}

function setGuideRect(element: HTMLElement, left: number, top: number, width: number, height: number): void {
  element.style.left = `${left}px`
  element.style.top = `${top}px`
  element.style.width = `${Math.max(0, width)}px`
  element.style.height = `${Math.max(0, height)}px`
}

function updateGuide(): void {
  if (guideStepIndex < 0) return
  const step = guideSteps[guideStepIndex]
  const target = document.querySelector<HTMLElement>(step.target)
  const overlay = document.querySelector<HTMLElement>('#guideOverlay')
  const spotlight = document.querySelector<HTMLElement>('#guideSpotlight')
  const card = document.querySelector<HTMLElement>('#guideCard')
  if (!target || !overlay || !spotlight || !card) return

  const padding = 8
  const targetRect = target.getBoundingClientRect()
  const left = Math.max(8, targetRect.left - padding)
  const top = Math.max(8, targetRect.top - padding)
  const right = Math.min(window.innerWidth - 8, targetRect.right + padding)
  const bottom = Math.min(window.innerHeight - 8, targetRect.bottom + padding)

  const shades = {
    top: overlay.querySelector<HTMLElement>('[data-shade="top"]')!,
    right: overlay.querySelector<HTMLElement>('[data-shade="right"]')!,
    bottom: overlay.querySelector<HTMLElement>('[data-shade="bottom"]')!,
    left: overlay.querySelector<HTMLElement>('[data-shade="left"]')!,
  }
  setGuideRect(shades.top, 0, 0, window.innerWidth, top)
  setGuideRect(shades.bottom, 0, bottom, window.innerWidth, window.innerHeight - bottom)
  setGuideRect(shades.left, 0, top, left, bottom - top)
  setGuideRect(shades.right, right, top, window.innerWidth - right, bottom - top)
  setGuideRect(spotlight, left, top, right - left, bottom - top)

  const cardWidth = Math.min(380, window.innerWidth - 32)
  const compact = window.innerWidth < 700
  const cardLeft = compact ? 16 : left >= cardWidth + 56 ? left - cardWidth - 40 : Math.max(16, right + 40)
  const cardTop = compact
    ? bottom + 220 < window.innerHeight
      ? bottom + 24
      : Math.max(16, top - 210)
    : Math.max(24, Math.min(window.innerHeight - 240, (top + bottom) / 2 - 100))
  card.style.width = `${cardWidth}px`
  card.style.left = `${Math.min(cardLeft, window.innerWidth - cardWidth - 16)}px`
  card.style.top = `${cardTop}px`

  const cardRect = card.getBoundingClientRect()
  if (compact) {
    const cardBelow = cardRect.top >= bottom
    const startX = cardRect.left + cardRect.width / 2
    const startY = cardBelow ? cardRect.top : cardRect.bottom
    const endX = (left + right) / 2
    const endY = cardBelow ? bottom + 6 : top - 6
    const bend = Math.abs(endY - startY) * 0.55
    document
      .querySelector<SVGPathElement>('#guideArrowPath')
      ?.setAttribute(
        'd',
        `M ${startX} ${startY} C ${startX} ${startY + (cardBelow ? -bend : bend)}, ${endX} ${endY + (cardBelow ? bend : -bend)}, ${endX} ${endY}`,
      )
    return
  }

  const cardOnLeft = cardRect.right <= left
  const startX = cardOnLeft ? cardRect.right : cardRect.left
  const startY = cardRect.top + cardRect.height / 2
  const endX = cardOnLeft ? left - 6 : right + 6
  const endY = (top + bottom) / 2
  const bend = Math.abs(endX - startX) * 0.55
  const path = document.querySelector<SVGPathElement>('#guideArrowPath')
  path?.setAttribute(
    'd',
    `M ${startX} ${startY} C ${startX + (cardOnLeft ? bend : -bend)} ${startY}, ${endX + (cardOnLeft ? -bend : bend)} ${endY}, ${endX} ${endY}`,
  )
}

function renderGuideStep(): void {
  const step = guideSteps[guideStepIndex]
  const icon = document.querySelector<HTMLElement>('#guideIcon')!
  icon.className = `guide-icon is-${step.icon}`
  icon.innerHTML = guideIcons[step.icon]
  document.querySelector<HTMLElement>('#guideStepLabel')!.textContent = `${guideStepIndex + 1} / ${guideSteps.length}`
  document.querySelector<HTMLElement>('#guideTitle')!.textContent = step.title
  document.querySelector<HTMLElement>('#guideDescription')!.textContent = step.description
  document.querySelector<HTMLElement>('#guideHint')!.textContent =
    guideStepIndex === guideSteps.length - 1 ? 'Click anywhere to finish' : 'Click anywhere to continue'
  document.querySelectorAll('#guideDots span').forEach((dot, index) => {
    dot.classList.toggle('is-active', index === guideStepIndex)
  })
  requestAnimationFrame(updateGuide)
}

function closeGuide(): void {
  guideStepIndex = -1
  document.querySelector<HTMLElement>('#guideOverlay')!.hidden = true
  document.body.classList.remove('guide-open')
}

function advanceGuide(): void {
  if (guideStepIndex === guideSteps.length - 1) {
    closeGuide()
    return
  }
  guideStepIndex += 1
  renderGuideStep()
}

function openGuide(): void {
  guideStepIndex = 0
  document.querySelector<HTMLElement>('#guideOverlay')!.hidden = false
  document.body.classList.add('guide-open')
  renderGuideStep()
}

function renderLocalPrompt(): void {
  document.querySelector<HTMLHeadingElement>('#appName')!.textContent = 'Local App'
  document.querySelector<HTMLParagraphElement>('#appDescription')!.textContent =
    'Open an .espbundle App or a .lua script from this computer.'
  document.querySelector<HTMLElement>('#entryPath')!.textContent = '-'
  document.querySelector<HTMLElement>('#fileCount')!.textContent = '0'
  document.querySelector<HTMLElement>('#sourceName')!.textContent = 'local'
  document.querySelector<HTMLAnchorElement>('#sourceLink')!.classList.add('is-hidden')
  document.querySelector<HTMLElement>('#motionControls')!.hidden = true
  const tagList = document.querySelector<HTMLDivElement>('#categoryTags')!
  tagList.innerHTML = '<span class="tag">local</span><span class="tag">ui</span>'
}

function renderApp(loaded: LoadedApp): void {
  document.querySelector<HTMLHeadingElement>('#appName')!.textContent = loaded.manifest.display_name || loaded.manifest.id
  const description = loaded.manifest.catalog?.description
  document.querySelector<HTMLParagraphElement>('#appDescription')!.textContent = Object.keys(loaded.capabilityMocks).length
    ? '示例数据 · Sample data'
    : typeof description === 'string' && description.trim() ? description : 'ESP-Claw Lua App'
  document.querySelector<HTMLElement>('#entryPath')!.textContent = loaded.entry
  document.querySelector<HTMLElement>('#fileCount')!.textContent = String(loaded.files.length)

  const sourceLink = document.querySelector<HTMLAnchorElement>('#sourceLink')!
  if (!loaded.source) {
    sourceLink.classList.add('is-hidden')
    sourceLink.removeAttribute('href')
  } else {
    sourceLink.classList.remove('is-hidden')
    sourceLink.href = buildWebUrl(loaded.source)
  }
  document.querySelector<HTMLElement>('#sourceName')!.textContent = loaded.source ? `Skills Lab · ${loaded.source.version}` : 'local'

  document.querySelector<HTMLElement>('#motionControls')!.hidden = !loaded.peripherals.includes('imu')
  const tagList = document.querySelector<HTMLDivElement>('#categoryTags')!
  tagList.innerHTML = loaded.peripherals.map((item) => `<span class="tag">${escapeHtml(item)}</span>`).join('')
}

function runLoadedApp(): void {
  if (loadingApp || !loadedApp || !runtimeReady || runtimeRunning) return
  applyRequestedResolution()
  setRunning(true)
  setStatus('Starting App...', 'loading')
  runtime?.run(loadedApp)
}

async function main(): Promise<void> {
  const iframe = renderShell()
  const motion = document.querySelector<HTMLElement>('#motionControls')!
  const motionAnchor = motion.nextElementSibling!
  const narrow = window.matchMedia('(max-width: 980px)')
  const placeMotion = () => {
    if (narrow.matches) document.querySelector('.preview')!.append(motion)
    else motionAnchor.before(motion)
  }
  narrow.addEventListener('change', placeMotion)
  placeMotion()
  const stick = document.querySelector<HTMLElement>('#motionStick')!
  const knob = stick.querySelector<HTMLElement>('.motion-knob')!
  let pointer: number | null = null
  const keys = new Set<string>()
  const tilt = (x: number, y: number, action?: string) => {
    const length = Math.max(1, Math.hypot(x, y))
    x /= length; y /= length
    knob.style.transform = `translate(${x * 54}px, ${y * 54}px)`
    runtime?.setMotion(x, y, action)
  }
  const reset = () => {
    const captured = pointer
    pointer = null
    keys.clear()
    if (captured !== null && stick.hasPointerCapture(captured)) stick.releasePointerCapture(captured)
    tilt(0, 0)
  }
  const move = (event: PointerEvent) => {
    if (event.pointerId !== pointer) return
    const box = stick.getBoundingClientRect()
    tilt((event.clientX - box.left - box.width / 2) / 54, (event.clientY - box.top - box.height / 2) / 54)
  }
  stick.addEventListener('pointerdown', (event) => {
    if (pointer !== null || event.button !== 0) return
    event.preventDefault()
    stick.focus({preventScroll: true})
    keys.clear()
    pointer = event.pointerId
    stick.setPointerCapture(pointer)
    move(event)
  })
  stick.addEventListener('pointermove', move)
  for (const name of ['pointerup', 'pointercancel', 'lostpointercapture'] as const) {
    stick.addEventListener(name, (event) => { if (event.pointerId === pointer) reset() })
  }
  // Clear held input when focus or pointer capture is lost.
  stick.addEventListener('blur', reset)
  window.addEventListener('blur', reset)
  document.addEventListener('visibilitychange', () => { if (document.hidden) reset() })
  for (const name of ['keydown', 'keyup'] as const) {
    stick.addEventListener(name, (event) => {
      if (!['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown'].includes(event.key)) return
      event.preventDefault()
      if (pointer !== null) return
      if (name === 'keydown') keys.add(event.key); else keys.delete(event.key)
      tilt(Number(keys.has('ArrowRight')) - Number(keys.has('ArrowLeft')), Number(keys.has('ArrowDown')) - Number(keys.has('ArrowUp')))
    })
  }
  document.querySelector('#motionShake')!.addEventListener('click', () => { reset(); tilt(0, 0, 'shake') })
  document.querySelector('#motionFlip')!.addEventListener('click', () => { keys.clear(); tilt(0, 0, 'flip') })
  document.querySelector('#motionReset')!.addEventListener('click', reset)
  runtime = new RuntimeHost(iframe, {
    onLog: (message, kind) => appendLog(message, kind),
    onState: (state, detail) => {
      if (state === 'ready') {
        runtimeReady = true
        setRunning(false)
        if (loadedApp && !loadingApp) setStatus('Runtime ready. Click Run to start.', 'ready')
      } else if (state === 'running') {
        setRunning(true)
        setStatus('Running in browser runtime.', 'running')
      } else if (state === 'stopping') {
        setStatus('Stopping runtime...', 'loading')
      } else if (state === 'exited') {
        setRunning(false)
        if (detail?.stopped || detail?.code === 0) {
          setStatus(detail.stopped ? 'Stopped.' : 'Run completed.', 'ready')
        } else {
          setStatus(`Runtime exited with code ${detail?.code ?? 1}.`, 'error')
        }
      } else if (state === 'error') {
        setRunning(false)
        setStatus('Runtime error. See log for details.', 'error')
      }
    },
    onResolution: setDisplayResolution,
  })

  const runButton = document.querySelector<HTMLButtonElement>('#run')
  const previewRunButton = document.querySelector<HTMLButtonElement>('#previewRun')
  const stopButton = document.querySelector<HTMLButtonElement>('#stop')
  const screenshotButton = document.querySelector<HTMLButtonElement>('#screenshot')
  const applyResolutionButton = document.querySelector<HTMLButtonElement>('#applyResolution')
  const clearLogButton = document.querySelector<HTMLButtonElement>('#clearLog')
  const guideButton = document.querySelector<HTMLButtonElement>('#guideButton')
  const guideOverlay = document.querySelector<HTMLElement>('#guideOverlay')
  const localUploadButton = document.querySelector<HTMLButtonElement>('#localUploadButton')!
  const localUpload = document.querySelector<HTMLInputElement>('#localUpload')

  runButton?.addEventListener('click', runLoadedApp)
  previewRunButton?.addEventListener('click', runLoadedApp)
  stopButton?.addEventListener('click', () => {
    runtime?.stop()
    setStatus('Stop requested...', 'loading')
  })
  applyResolutionButton?.addEventListener('click', applyRequestedResolution)
  screenshotButton?.addEventListener('click', async () => {
    if (!runtime) return
    try {
      const shot = await runtime.captureScreenshot()
      const link = document.createElement('a')
      const appId = (loadedApp?.manifest.id || 'esp-claw-sim').replace(/[^A-Za-z0-9._-]/g, '_')
      link.href = shot.dataUrl
      link.download = `${appId}-${shot.width}x${shot.height}.png`
      document.body.appendChild(link)
      link.click()
      link.remove()
      appendLog(`saved screenshot ${shot.width}x${shot.height}`)
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error)
      appendLog(message, 'error')
      setStatus(message, 'error')
    }
  })
  guideButton?.addEventListener('click', openGuide)
  guideOverlay?.addEventListener('click', advanceGuide)
  window.addEventListener('resize', updateGuide)
  window.addEventListener('scroll', updateGuide, true)
  window.addEventListener('keydown', (event) => {
    if (guideStepIndex < 0) return
    if (event.key === 'Escape') closeGuide()
    if (event.key === 'Enter' || event.key === ' ') {
      event.preventDefault()
      advanceGuide()
    }
  })
  localUploadButton.addEventListener('click', () => localUpload?.click())
  localUpload?.addEventListener('change', async () => {
    const file = localUpload.files?.[0]
    localUpload.value = ''
    if (!file) return
    const generation = ++loadGeneration
    try {
      loadingApp = true
      setRunning(runtimeRunning)
      const next = await createLocalApp(file)
      if (generation !== loadGeneration) return
      loadingApp = false
      loadedApp = next
      renderApp(loadedApp)
      appendLog(`opened local file ${file.name}`)
      if (runtimeRunning) runtime?.run(next)
      else if (runtimeReady) runLoadedApp()
      else setStatus('App loaded. Waiting for runtime...', 'ready')
    } catch (error) {
      if (generation !== loadGeneration) return
      loadingApp = false
      setRunning(runtimeRunning)
      const message = error instanceof Error ? error.message : String(error)
      appendLog(message, 'error')
      setStatus(message, 'error')
    }
  })
  clearLogButton?.addEventListener('click', () => {
    const log = document.querySelector<HTMLOListElement>('#log')
    if (log) log.innerHTML = ''
  })
  renderLocalPrompt()
  localUploadButton.disabled = true
  try {
    appendLog('loading runtime')
    await runtime.load()
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error)
    appendLog(message, 'error')
    setStatus(message, 'error')
    setRunning(false)
    return
  }
  localUploadButton.disabled = false
  const generation = ++loadGeneration
  try {
    const params = readSimulatorParams()
    if (!params) {
      setStatus('Open an .espbundle or .lua file to run.', 'ready')
      return
    }
    loadingApp = true
    setRunning(false)
    setStatus('Loading App from Skills Lab...', 'loading')
    const next = await loadApp(params)
    if (generation !== loadGeneration) return
    loadedApp = next
    renderApp(next)
    appendLog(`loaded ${next.files.length} files`)
    setStatus(runtimeReady ? 'Runtime ready. Click Run to start.' : 'App loaded. Waiting for runtime...', 'ready')
  } catch (error) {
    if (generation !== loadGeneration) return
    const message = error instanceof Error ? error.message : String(error)
    appendLog(message, 'error')
    setStatus(message, 'error')
  } finally {
    if (generation === loadGeneration) {
      loadingApp = false
      setRunning(false)
    }
  }
}

main()
