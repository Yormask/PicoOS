// Runs the real firmware on an emulated Pico (RP2040) and talks to it over emulated USB.
// There is no emulator for the Pico 2 W, so this can't test its Wi-Fi LED or its flash chip.
// Flash erase, write and ID calls are caught here, because the emulator doesn't have them.
import fs from 'fs';
import { execFileSync } from 'child_process';
import { Simulator, USBCDC, ConsoleLogger, LogLevel } from 'rp2040js';
import { bootromB1 } from './bootrom.js';

const dir = process.argv[2];
const syms = {};
for (const l of execFileSync('arm-none-eabi-nm', [dir + '/picoos.elf']).toString().split('\n')) {
  const [address, , name] = l.split(' ');
  syms[name] = parseInt(address, 16);
}
const image = new Uint8Array(2 * 1024 * 1024).fill(0xff);     // the flash chip, kept between boots
const uf2 = fs.readFileSync(dir + '/picoos.uf2');
for (let o = 0; o < uf2.length; o += 512) {
  image.set(uf2.subarray(o + 32, o + 32 + uf2.readUInt32LE(o + 16)), uf2.readUInt32LE(o + 12) - 0x10000000);
}
let failed = 0;
const check = (ok, text) => { if (!ok) { failed++; console.log('FAIL ' + text); } };
const PROMPT = /pico:\/\$ $/;
const plain = (s) => s.replace(/\x1b\[[0-9;?]*[A-Za-z]/g, '');

// steps: [what to type, what must appear before the next prompt]
function boot(steps) {
  return new Promise((done) => {
    const sim = new Simulator(), mcu = sim.rp2040, core = mcu.core;
    mcu.loadBootrom(bootromB1);
    mcu.logger = new ConsoleLogger(LogLevel.Error);
    mcu.flash.set(image);
    for (const n of [14, 16]) {     // connect each output to its own input, as on the real chip
      const pin = mcu.gpio[n];
      pin.addListener(() => pin.setInputValue(pin.value === 1 || pin.value === 3));
    }
    mcu.gpio[15].setInputValue(false);
    const run = core.executeInstruction.bind(core);
    core.executeInstruction = () => {
      const r = core.registers, pc = core.PC;
      if (pc === syms.flash_range_erase) {
        check(r[0] % 4096 === 0 && r[0] >= 0xff000, 'erase at ' + r[0]);
        mcu.flash.fill(0xff, r[0], r[0] + r[1]);
      } else if (pc === syms.flash_range_program) {
        check(r[0] % 256 === 0 && r[2] % 256 === 0 && r[1] >>> 28 === 2, 'write at ' + r[0]);
        for (let i = 0; i < r[2]; i++) mcu.flash[r[0] + i] &= mcu.readUint8(r[1] + i);
      } else if (pc === syms.flash_get_unique_id) {
        for (let i = 0; i < 8; i++) mcu.writeUint8(r[0] + i, 0x10 + i);
      } else {
        return run();
      }
      core.PC = r[14] & ~1;
      return 10;
    };
    const cdc = new USBCDC(mcu.usbCtrl);
    const send = (s) => { for (const b of Buffer.from(s)) cdc.sendSerialByte(b); };
    let seen = '', step = -1;
    cdc.onSerialData = (data) => {
      seen += Buffer.from(data).toString('latin1');
      if (seen.includes('\x1b[6n')) { seen = ''; send('\x1b[24;80R'); return; }
      if (step >= steps.length || !PROMPT.test(plain(seen)) || (step >= 0 && !seen.includes('\n'))) return;
      if (step >= 0) {
        const got = plain(seen).slice(plain(seen).indexOf('\n') + 1);
        check(got.includes(steps[step][1]), `${steps[step][0]}\n   got: ${JSON.stringify(got)}\n  want: ${steps[step][1]}`);
      }
      seen = '';
      if (++step < steps.length) { send(steps[step][0] + '\r'); return; }
      image.set(mcu.flash.subarray(0, image.length));
      sim.stop();
      done();
    };
    core.PC = 0x10000000;
    sim.execute();
  });
}
setTimeout(() => { console.log('FAIL: it hangs'); process.exit(2); }, 60000);

await boot([
  ['info', 'RP2040'], ['ls', 'welcome.txt'], ['pin 15', 'held LOW'], ['if 15 0 echo PRESSED', 'PRESSED'],
  ['set 16 1', 'HIGH'], ['toggle 16', 'LOW'], ['get 16', '0'], ['pwm 17 101', 'usage'], ['calc 10/4', '2.5\r'], ['date zone Prague; date set 2027-07-01 12:00', 'Thursday 2027-07-01 12:00:00  Europe/Prague'], ['stamp calc 1+1', '2027-07-01 12:00:0'],
  ['echo saved > note.txt; cat welcome.txt demo.sh >> note.txt', ''], ['every 20 toggle 16', 'job 1 started'],
  ['status', 'jobs       1 running'], ['sleep 100; jobs', 'toggle 16'], ['kill 1', 'stopped'], ['temp > t.txt; cat t.txt', ' C\r'], ['sh demo.sh', 'Done.'],
  ['echo sh l.sh > l.sh; sh l.sh', 'too many scripts'],
  ['echo "set 14 1; every 100 echo tick >> b.txt" > boot.sh', ''], ['cat boot.sh', 'tick'],
]);
await boot([    // power off, power on
  ['cat note.txt', 'saved\r\nWelcome'], ['date', 'not set yet'], ['date zone', 'Europe/Prague'], ['pin 14', 'output HIGH'], ['status', 'pins       GP14 output HIGH'], ['jobs', 'every 100 ms'], ['sleep 300; cat b.txt', 'tick\r\ntick'],
]);
console.log(failed ? `${failed} failed` : 'all emulator tests passed');
process.exit(failed ? 1 : 0);
