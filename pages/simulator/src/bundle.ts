// ESPCLAW bundle v1 (Skills Lab package-format). Offsets are relative to the data section.
const FIXED_HEADER = 16
const MAX_HEADER = 1024 ** 2
const MAX_DATA = 10 * 1024 ** 2
const MAX_FILES = 4096
const MAX_PATH = 240
export const MAX_BUNDLE = FIXED_HEADER + MAX_HEADER + MAX_DATA
const utf8 = new TextDecoder('utf-8', { fatal: true })
const encoder = new TextEncoder()

const crcTable = Uint32Array.from({ length: 256 }, (_, value) => {
  for (let bit = 0; bit < 8; bit++) value = (value >>> 1) ^ ((value & 1) ? 0xedb88320 : 0)
  return value
})

function crc32(bytes: Uint8Array): string {
  let value = 0xffffffff
  for (const byte of bytes) value = (value >>> 8) ^ crcTable[(value ^ byte) & 255]
  return ((~value) >>> 0).toString(16).padStart(8, '0')
}

export function validatePath(path: string): string {
  if (typeof path !== 'string' || /[\ud800-\udfff]/u.test(path) || encoder.encode(path).length > MAX_PATH ||
      /[\x00-\x1f\x7f:\\]/.test(path) || path.split('/').some(part => !part || /[. ]$/.test(part))) {
    throw new Error(`Invalid App file path: ${path}`)
  }
  return path
}

function compareBytes(a: Uint8Array, b: Uint8Array): number {
  for (let i = 0; i < Math.min(a.length, b.length); i++) {
    if (a[i] !== b[i]) return a[i] - b[i]
  }
  return a.length - b.length
}

export function parseBundle(bytes: Uint8Array): Map<string, Uint8Array> {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength)
  if (bytes.length < FIXED_HEADER || bytes.length > MAX_BUNDLE ||
      utf8.decode(bytes.subarray(0, 8)) !== 'ESPCLAW\0' ||
      view.getUint16(8, true) !== 1 || view.getUint16(10, true) !== 0) {
    throw new Error('Expected an ESPCLAW v1 App bundle')
  }
  const size = view.getUint32(12, true)
  const start = FIXED_HEADER + size
  if (size > MAX_HEADER || start > bytes.length || bytes.length - start > MAX_DATA) {
    throw new Error('Invalid bundle header or data size')
  }
  const entries = JSON.parse(utf8.decode(bytes.subarray(FIXED_HEADER, start)))?.files
  if (!Array.isArray(entries) || !entries.length || entries.length > MAX_FILES) throw new Error('Invalid bundle file table')
  const files = new Map<string, Uint8Array>()
  const paths = new Set<string>()
  const directories = new Set<string>()
  let previous: Uint8Array = new Uint8Array()
  let offset = 0
  for (const entry of entries) {
    const path = validatePath(entry?.path)
    const encoded = encoder.encode(path)
    if (compareBytes(previous, encoded) >= 0) throw new Error(`Duplicate or unsorted path: ${path}`)
    previous = encoded
    const key = path.normalize('NFC').toLowerCase()
    if (paths.has(key) || directories.has(key)) throw new Error(`Conflicting path: ${path}`)
    paths.add(key)
    for (let i = key.indexOf('/'); i !== -1; i = key.indexOf('/', i + 1)) {
      const parent = key.slice(0, i)
      if (paths.has(parent)) throw new Error(`Conflicting path: ${path}`)
      directories.add(parent)
    }
    if (entry.offset !== offset || !Number.isSafeInteger(entry.size) || entry.size < 0 ||
        entry.size > bytes.length - start - offset) throw new Error(`Invalid bundle range: ${path}`)
    const content = bytes.subarray(start + offset, start + offset + entry.size)
    if (entry.crc32 !== crc32(content)) throw new Error(`CRC32 mismatch: ${path}`)
    files.set(path, content)
    offset += entry.size
  }
  if (start + offset !== bytes.length) throw new Error('Unexpected trailing bundle data')
  return files
}
