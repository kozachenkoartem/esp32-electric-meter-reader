(function () {
  function normalize(value) { return value.replace(/^0+(?=\d)/, ''); }
  function subtract(left, right) {
    left = normalize(left); right = normalize(right);
    const negative = left.length < right.length || (left.length === right.length && left < right);
    if (negative) [left, right] = [right, left];
    let borrow = 0, result = '';
    for (let i = 0; i < left.length; ++i) {
      let digit = Number(left[left.length - 1 - i]) - borrow - (i < right.length ? Number(right[right.length - 1 - i]) : 0);
      if (digit < 0) { digit += 10; borrow = 1; } else borrow = 0;
      result = String(digit) + result;
    }
    result = normalize(result).padStart(7, '0');
    return (negative ? '-' : '+') + result.slice(0, -6) + '.' + result.slice(-6);
  }
  globalThis.deviceEventLabel = event => {
    const code = Number(event && event.event_code);
    if (code === 0x1101) {
      const match = typeof event.subject === 'string' && /^(\d+)\.(\d{6}) -> (\d+)\.(\d{6}) kWh$/.exec(event.subject);
      return match ? 'Reading correction (' + subtract(match[3] + match[4], match[1] + match[2]) + ' kWh)' : 'Reading correction';
    }
    if (code === 0x1102) return 'Meter constant changed';
    if (code === 0x1103) return 'Initial meter configuration';
    if (code === 0x1104) return 'Correction outcome uncertain; verify the meter';
    return '';
  };
  globalThis.deviceExtension = (root, call) => {
    const title = document.createElement('h2'), link = document.createElement('a');
    title.textContent = 'Electricity meter';
    link.href = '/meter';
    link.textContent = 'Open meter diagnostics';
    root.append(title, link);
    const form = document.createElement('form'), kind = document.createElement('select');
    const reading = document.createElement('input'), factor = document.createElement('input');
    const status = document.createElement('p'), submit = document.createElement('button');
    const retry = document.createElement('button'), discard = document.createElement('button');
    const receiptInfo = document.createElement('pre');
    const text = (tag, value) => { const node = document.createElement(tag); node.textContent = value; return node; };
    for (const [value, label] of [['reading', 'Correct meter reading'], ['factor', 'Change pulses per kWh'], ['commission', 'Set reading when no counter record exists']]) {
      const option = document.createElement('option'); option.value = value; option.textContent = label; kind.append(option);
    }
    reading.type = 'text'; reading.inputMode = 'decimal'; reading.autocomplete = 'off';
    factor.type = 'text'; factor.inputMode = 'numeric'; factor.autocomplete = 'off';
    submit.type = 'submit'; submit.textContent = 'Apply';
    retry.type = discard.type = 'button'; retry.textContent = 'Check pending operation'; discard.textContent = 'Forget pending operation';
    form.append(text('p', 'Action'), kind, text('p', 'Reading from meter (kWh)'), reading,
      text('p', 'Meter constant (pulses per kWh)'), factor, submit);
    root.append(form, status, retry, discard, receiptInfo,
      text('p', 'Read the physical meter immediately before correcting. A constant change discards any fraction smaller than one mWh.'));
    const keyPrefix = 'meter-correction-pending-v1:';
    let active = true, working = false, timer = 0, pending = null, pendingKey = '', storageReady = true;
    const display = message => { if (active) status.textContent = message; };
    const showReceipt = state => {
      if (!active) return;
      const receipt = state.correction;
      if (!receipt || !/^[0-9a-f]{32}$/.test(receipt.operation_id || '') ||
          !/^[0-9a-f]{32}$/.test(state.counter_epoch || '') || !/^[0-9]+$/.test(receipt.requested_mwh || '') ||
          typeof state.device_id !== 'string' || typeof state.meter_id !== 'string' ||
          !Number.isInteger(receipt.requested_k) || receipt.requested_k < 1 || receipt.requested_k > 1000000 ||
          !['completed', 'uncertain'].includes(receipt.outcome)) {
        receiptInfo.textContent = ''; return;
      }
      const energy = receipt.requested_mwh.padStart(7, '0');
      receiptInfo.textContent = 'Last recorded operation: ' + receipt.outcome + '\nDevice: ' + state.device_id +
        '\nMeter: ' + state.meter_id + '\nOperation ID: ' + receipt.operation_id + '\nEpoch: ' + state.counter_epoch +
        '\nEntered reading: ' + energy.slice(0, -6) + '.' + energy.slice(-6) + ' kWh\nConstant: ' + receipt.requested_k + ' pulses/kWh';
    };
    const buttons = () => { submit.disabled = working || !!pending || !storageReady; retry.disabled = working || !pending; discard.disabled = working || !pending; };
    const loadPending = () => {
      try {
        pending = null; pendingKey = '';
        for (let i = 0; i < localStorage.length; ++i) {
          const key = localStorage.key(i);
          if (!key || !key.startsWith(keyPrefix)) continue;
          const item = JSON.parse(localStorage.getItem(key));
          if (!item || !item.command || !/^[0-9a-f]{32}$/.test(item.command.operation_id) || key !== keyPrefix + item.command.operation_id)
            throw Error('Invalid pending operation');
          pending = item; pendingKey = key; break;
        }
      } catch (error) { storageReady = false; throw error; }
    };
    try { loadPending(); }
    catch (_) { storageReady = false; display('Pending-operation storage is unavailable.'); }
    buttons();
    async function check() {
      if (!active || working || !pending) return;
      clearTimeout(timer); timer = 0;
      working = true; buttons();
      try {
        const state = await call('/api/v1/status');
        if (!active) return;
        if (state.device_id !== pending.device_id || state.meter_id !== pending.meter_id) throw Error('Pending operation belongs to a different meter.');
        const result = await call('/api/meter/correction', 'POST', pending.command);
        if (!active) return;
        if (result.operation_id !== pending.command.operation_id) throw Error('Unexpected operation identifier.');
        if (result.status === 'complete' || result.status === 'uncertain') {
          localStorage.removeItem(pendingKey); loadPending();
          const message = result.status === 'complete' ? 'Correction completed.' : 'Outcome uncertain. Verify the physical meter and enter a fresh reading.';
          display(message + (pending ? ' Another correction is pending. Check its result before continuing.' : ''));
          call('/api/v1/status').then(showReceipt).catch(() => { if (active) receiptInfo.textContent = ''; });
        } else if (result.status === 'pending') {
          display('Correction pending; waiting for the durable journal.');
          timer = setTimeout(check, 2000);
        } else throw Error('Unexpected operation status.');
      } catch (error) { display('Outcome not confirmed: ' + error.message + ' Check again before entering another reading.'); }
      finally { working = false; if (active) buttons(); }
    }
    form.onsubmit = async event => {
      event.preventDefault();
      if (working || pending || !storageReady) return;
      working = true; buttons();
      try {
        const state = await call('/api/v1/status');
        if (!active) return;
        const command = {kind: kind.value, reading_kwh: kind.value === 'factor' ? '' : reading.value.trim(),
          impulses_per_kwh: factor.value.trim(), revision: state.correction_revision || '0',
          epoch: kind.value === 'commission' ? '' : state.counter_epoch, boot_id: state.boot_id};
        const prepared = await call('/api/meter/correction/prepare', 'POST', command);
        if (!active) return;
        if (!/^[0-9a-f]{32}$/.test(prepared.operation_id)) throw Error('Invalid operation identifier.');
        command.operation_id = prepared.operation_id;
        const candidate = {device_id: state.device_id, meter_id: state.meter_id, command};
        loadPending();
        if (pending) throw Error('Another correction is pending. Check its result first.');
        const key = keyPrefix + command.operation_id, saved = JSON.stringify(candidate);
        localStorage.setItem(key, saved);
        if (localStorage.getItem(key) !== saved) throw Error('Cannot save the pending operation.');
        pending = candidate; pendingKey = key;
        display('Operation prepared. Checking its result.');
      } catch (error) { display('Could not prepare correction: ' + error.message); }
      finally { working = false; if (active) buttons(); }
      if (active && pending) check();
    };
    retry.onclick = check;
    discard.onclick = () => {
      if (!pending || working || !confirm('The operation may have been applied. Verify the meter before forgetting it. Continue?')) return;
      try { localStorage.removeItem(pendingKey); loadPending(); display('Pending operation forgotten. Verify the physical meter before continuing.'); buttons(); }
      catch (_) { display('Could not update pending-operation storage.'); }
    };
    call('/api/v1/status').then(state => {
      if (!active) return;
      showReceipt(state);
      factor.value = String(state.impulses_per_kwh || '');
      if (state.storage && state.storage.state === 'UNCOMMISSIONED') {
        kind.value = 'commission';
        if (!pending) display('No saved counter record was found. Previous history cannot be reconstructed from the device.');
      }
      if (pending) display('A previous correction has an unconfirmed outcome. Check it before continuing.');
    }).catch(error => display('Meter status unavailable: ' + error.message));
    return () => { active = false; clearTimeout(timer); };
  };
}());
