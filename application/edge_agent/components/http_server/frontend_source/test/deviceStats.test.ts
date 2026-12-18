import { test } from 'node:test';
import assert from 'node:assert/strict';
import { cpuUsage, formatBytes, formatUptime, usedPercent } from '../src/state/deviceStats.ts';

test('cpu usage comes from counter deltas and rejects incomparable samples', () => {
  const usage = cpuUsage({ total: 1000, idle: [500, 900] }, { total: 2000, idle: [1250, 1900] });
  assert.deepEqual(usage, { total: 12.5, cores: [25, 0] });
  assert.equal(cpuUsage({ total: 5000, idle: [10] }, { total: 100, idle: [5] }), null);
  assert.equal(cpuUsage({ total: 100, idle: [10] }, { total: 100, idle: [10] }), null);
  assert.equal(cpuUsage({ total: 100, idle: [10] }, { total: 200, idle: [10, 10] }), null);
  assert.deepEqual(cpuUsage({ total: 0, idle: [0] }, { total: 100, idle: [150] })?.cores, [0]);
});

test('memory and uptime formatting', () => {
  assert.equal(usedPercent(200, 50), 75);
  assert.equal(usedPercent(0, 0), 0);
  assert.equal(formatBytes(512), '512 B');
  assert.equal(formatBytes(1536), '1.5 KiB');
  assert.equal(formatBytes(8 * 1024 * 1024), '8.0 MiB');
  assert.equal(formatUptime(3725), '01:02:05');
  assert.equal(formatUptime(2 * 86400 + 59), '2d 00:00:59');
});
