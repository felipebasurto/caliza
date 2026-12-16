// SPDX-License-Identifier: GPL-3.0-or-later
// ps4-waker's CLI "start" defaults to dismissing a close-application dialog.
// A lab run must never confirm that dialog on behalf of the player.
const path = require('node:path');
const fs = require('node:fs');

async function start(device, address, action = "start") {
  const info = await device.getDeviceStatus();
  if (info.address !== address || info.statusCode !== '200' || info['host-type'] !== 'PS4')
    throw new Error('Expected the paired PS4 to be awake');
  const current = info['running-app-titleid'];
  if (action === 'standby') {
    if (current !== 'ZERU00001') throw new Error('Caliza is not the active application');
    await device.turnOff();
    return;
  }
  if (action !== 'start') throw new Error('Unknown action');
  if (current === 'ZERU00001') return;
  if (current || info['running-app-name'])
    throw new Error('Another application is active. Leaving it open.');
  await device.startTitle('ZERU00001', {autoQuit: false});
}

module.exports = start;
if (require.main === module) {
  const [, , executable, address, action] = process.argv;
  const {Device} = require(path.resolve(path.dirname(fs.realpathSync(executable)), '..'));
  const device = new Device({address});
  start(device, address, action).finally(() => device.close()).catch(error => {
    console.error(error.message);
    process.exitCode = 1;
  });
}
