import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';

const source = readFileSync(new URL('../../components/meter_management/meter_extension.js', import.meta.url), 'utf8');
const context = {};
runInNewContext(source, context);
assert.equal(context.deviceEventLabel({ event_code: 0x1101, subject: '12567.500000 -> 13123.400000 kWh' }),
  'Reading correction (+555.900000 kWh)');
assert.equal(context.deviceEventLabel({ event_code: 0x1101, subject: '13123.400000 -> 12567.500000 kWh' }),
  'Reading correction (-555.900000 kWh)');
assert.equal(context.deviceEventLabel({ event_code: 0x1101, subject: '0.000000 -> 18446744073709.551615 kWh' }),
  'Reading correction (+18446744073709.551615 kWh)');
assert.equal(context.deviceEventLabel({ event_code: 0x1101, subject: 'Unknown -> 1.000000 kWh' }), 'Reading correction');
assert.equal(context.deviceEventLabel({ event_code: 0x1102, subject: '1600 -> 1000 pulses/kWh' }), 'Meter constant changed');
assert.equal(context.deviceEventLabel({ event_code: 0x1103 }), 'Initial meter configuration');
assert.equal(context.deviceEventLabel({ event_code: 0x1104 }), 'Correction outcome uncertain; verify the meter');
assert.equal(context.deviceEventLabel({ event_code: 9999 }), '');

class Element {
  constructor(tag) { this.tag = tag; this.children = []; this.value = ''; this.disabled = false; }
  append(...children) { this.children.push(...children); }
}
const memory = new Map(), timers = [];
const browser = {
  document: { createElement: tag => new Element(tag) },
  localStorage: { get length() { return memory.size; }, key: index => [...memory.keys()][index] || null,
    getItem: key => memory.get(key) || null, setItem: (key, value) => memory.set(key, value), removeItem: key => memory.delete(key) },
  setTimeout: fn => { timers.push(fn); return timers.length; }, clearTimeout: () => {}, confirm: () => true,
};
runInNewContext(source, browser);
const state = { device_id: 'meter', meter_id: 'main', boot_id: '4'.repeat(32), counter_epoch: '1'.repeat(32),
  correction_revision: '7', impulses_per_kwh: 1600, storage: { state: 'READY' } };
const calls = [];
let result = 'pending';
const call = async (path, method, body) => {
  calls.push({path, method, body});
  if (path === '/api/v1/status') return state;
  if (path.endsWith('/prepare')) return {operation_id: '2'.repeat(32)};
  return {operation_id: body.operation_id, status: result};
};
const root = new Element('root');
const cleanup = browser.deviceExtension(root, call);
await new Promise(resolve => setImmediate(resolve));
const form = root.children[2], action = form.children[1], reading = form.children[3], factor = form.children[5];
action.value = 'reading'; reading.value = '12.345678'; factor.value = '1600';
await form.onsubmit({preventDefault() {}});
await new Promise(resolve => setImmediate(resolve));
assert.equal(calls.filter(item => item.path === '/api/meter/correction').length, 1);
assert.equal(JSON.parse(memory.get('meter-correction-pending-v1:' + '2'.repeat(32))).command.reading_kwh, '12.345678');
assert.equal(root.children[2].children[6].disabled, true);
assert.equal(timers.length, 1);
result = 'uncertain';
timers.shift()();
await new Promise(resolve => setImmediate(resolve));
assert.equal(memory.size, 0);
assert.match(root.children[3].textContent, /Outcome uncertain/);
cleanup();

const unavailable = { ...browser, localStorage: { get length() { throw Error('unavailable'); } } };
runInNewContext(source, unavailable);
const blockedRoot = new Element('root');
const blockedCleanup = unavailable.deviceExtension(blockedRoot, call);
await new Promise(resolve => setImmediate(resolve));
assert.equal(blockedRoot.children[2].children[6].disabled, true);
assert.match(blockedRoot.children[3].textContent, /storage is unavailable/);
blockedCleanup();

let lost = true;
const reconnectCall = async (path, method, body) => {
  if (path === '/api/v1/status') return state;
  if (path.endsWith('/prepare')) return {operation_id: 'a'.repeat(32)};
  if (lost) throw Error('connection lost');
  assert.equal(body.operation_id, 'a'.repeat(32));
  return {operation_id: body.operation_id, status: 'complete'};
};
const firstRoot = new Element('root');
const firstCleanup = browser.deviceExtension(firstRoot, reconnectCall);
await new Promise(resolve => setImmediate(resolve));
const firstForm = firstRoot.children[2];
firstForm.children[1].value = 'reading'; firstForm.children[3].value = '3'; firstForm.children[5].value = '1600';
await firstForm.onsubmit({preventDefault() {}});
await new Promise(resolve => setImmediate(resolve));
assert.match(firstRoot.children[3].textContent, /Outcome not confirmed/);
assert.equal(JSON.parse(memory.get('meter-correction-pending-v1:' + 'a'.repeat(32))).command.operation_id, 'a'.repeat(32));
firstCleanup();
lost = false;
const secondRoot = new Element('root');
const secondCleanup = browser.deviceExtension(secondRoot, reconnectCall);
await new Promise(resolve => setImmediate(resolve));
assert.equal(secondRoot.children[2].children[6].disabled, true);
await secondRoot.children[4].onclick();
assert.equal(memory.size, 0);
assert.match(secondRoot.children[3].textContent, /Correction completed/);
secondCleanup();

memory.set('meter-correction-pending-v1:' + 'b'.repeat(32), JSON.stringify({device_id: 'other', meter_id: 'main', command: {operation_id: 'b'.repeat(32)}}));
const wrongRoot = new Element('root');
let wrongSubmissions = 0;
const wrongCleanup = browser.deviceExtension(wrongRoot, async path => {
  if (path === '/api/v1/status') return state;
  ++wrongSubmissions; return {};
});
await new Promise(resolve => setImmediate(resolve));
await wrongRoot.children[4].onclick();
assert.equal(wrongSubmissions, 0);
assert.match(wrongRoot.children[3].textContent, /different meter/);
assert.equal(memory.size, 1);
wrongCleanup();
memory.clear();
for (const id of ['c'.repeat(32), 'd'.repeat(32)])
  memory.set('meter-correction-pending-v1:' + id, JSON.stringify({device_id: 'meter', meter_id: 'main', command: {operation_id: id}}));
const multipleRoot = new Element('root');
const multipleCleanup = browser.deviceExtension(multipleRoot, async (path, method, body) =>
  path === '/api/v1/status' ? state : {operation_id: body.operation_id, status: 'uncertain'});
await new Promise(resolve => setImmediate(resolve));
await multipleRoot.children[4].onclick();
assert.equal(memory.size, 1);
assert.ok(memory.has('meter-correction-pending-v1:' + 'd'.repeat(32)));
assert.match(multipleRoot.children[3].textContent, /Outcome uncertain.*Another correction is pending/);
assert.equal(multipleRoot.children[2].children[6].disabled, true);
multipleCleanup();
memory.clear();
const uncommissionedRoot = new Element('root');
const uncommissionedCleanup = browser.deviceExtension(uncommissionedRoot, async () => ({...state, storage: {state: 'UNCOMMISSIONED'}}));
await new Promise(resolve => setImmediate(resolve));
assert.equal(uncommissionedRoot.children[2].children[1].value, 'commission');
assert.match(uncommissionedRoot.children[3].textContent, /Previous history cannot be reconstructed/);
uncommissionedCleanup();
const receiptRoot = new Element('root');
const receiptCleanup = browser.deviceExtension(receiptRoot, async () => ({...state, correction: {
  operation_id: 'a'.repeat(32), requested_mwh: '18446744073709551615', requested_k: 1600, outcome: 'completed'
}}));
await new Promise(resolve => setImmediate(resolve));
assert.match(receiptRoot.children[6].textContent, /Operation ID: a{32}/);
assert.match(receiptRoot.children[6].textContent, /Entered reading: 18446744073709\.551615 kWh/);
receiptCleanup();
