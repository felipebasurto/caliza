// SPDX-License-Identifier: GPL-3.0-or-later
const assert = require('node:assert/strict');
const start = require('./lab_start.cjs');

async function test() {
  const address = '192.168.0.4';
  const info = {address, statusCode: '200', 'host-type': 'PS4'};
  const calls = [];
  const device = {
    getDeviceStatus: async () => info,
    turnOff: async () => calls.push('standby'),
    startTitle: async (...args) => calls.push(args),
  };
  await assert.rejects(start(device, '192.168.0.5'));
  info['running-app-titleid'] = 'TEST00001';
  await assert.rejects(start(device, address));
  await assert.rejects(start(device, address, 'standby'));
  info['running-app-titleid'] = 'ZERU00001';
  await start(device, address);
  assert.equal(calls.length, 0);
  await start(device, address, 'standby');
  assert.equal(calls.pop(), 'standby');
  delete info['running-app-titleid'];
  await start(device, address);
  assert.deepEqual(calls, [['ZERU00001', {autoQuit: false}]]);
}

test().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
